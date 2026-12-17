#include "pch.h"
#include "SNES/SnesTurboAudio.h"
#include "SNES/Spc.h"
#include "SNES/IkumSequencer.h"
#include "SNES/SnesCpu.h"
#include "SNES/DSP/Dsp.h"
#include "NES/NesTurboAudioStorage.h"
#include "Shared/MessageManager.h"

#include "SNES/TurboAudio/Analysis.h"

using namespace SnesAudio;

namespace
{
	// SPC ticks are counted in half-cycles, at 64 ticks per DSP sample.
	constexpr uint64_t TicksPerSecond = Spc::SpcSampleRate * 64;
	constexpr uint64_t CommandTimeout = TicksPerSecond / 3;
	constexpr uint64_t UploadTimeout = 4 * TicksPerSecond;
}

SnesTurboAudio::SnesTurboAudio(Spc& live, string hash)
	: _live(live), _analysis(std::make_unique<Analysis>()), _hash(std::move(hash))
{
	NesTurboAudioStorage storage(_hash);
	_generation = storage.Generation();
	if(storage.IsValid()) _savedProfile = storage.Profile();
	RestoreProfile();
}

SnesTurboAudio::~SnesTurboAudio() = default;

string SnesTurboAudio::Profile(Protocol protocol) const
{
	return "MesenSnesTurboAudio1\n" + _hash + "\n" + Lookup(protocol).Profile + "\n";
}

void SnesTurboAudio::RestoreProfile()
{
	_driver.reset();
	for(const auto& entry : Drivers) {
		if(_savedProfile == Profile(entry.Kind)) {
			_driver = entry.Create();
			break;
		}
	}
	_verified = bool(_driver);
}

bool SnesTurboAudio::DriverReady() const
{
	return _driver && _driver->Ready(_live._state) && (_driver->Kind != Protocol::Ikum ||
		!memcmp(_live._memoryManager->DebugGetWorkRam() + 0x1FF0, "IKUM0507", 8));
}

void SnesTurboAudio::Configure(unsigned speed, bool analyze, bool playback)
{
	if(_speed != speed) _fraction = 0;
	_speed = speed;
	if(_analyze != analyze) {
		_analysis->Restart();
		if(!_verified) {
			Stop();
			RestoreProfile();
		}
		_analyze = analyze;
	}
	if(_active && !playback) Stop();
	// Once started, keep the same song position on returning to 1x.
	if(!_player && _verified && playback && speed > 100 && DriverReady() &&
		_driver->Boundary(_live._state) && !_driver->Busy() && !_driver->Invalid) {
		_active = true;
		Snapshot();
	}
}

void SnesTurboAudio::Stop()
{
	_player.reset();
	_ikum.reset();
	if(_driver) _driver->ClearPlayback();
	_active = false;
	_matchedSamples = 0;
}

void SnesTurboAudio::Reject()
{
	Stop();
	_analysis->Reject();
	if(_analyze || _analysis->Exhausted()) {
		_driver.reset();
		_verified = false;
		MessageManager::Log(_analysis->Exhausted() ?
			"[SNES Turbo] Analysis retry limit reached, using native audio" :
			"[SNES Turbo] Audio protocol rejected, checking new traffic");
	} else {
		// No automatic reclassification or storage writes in read-only mode.
		_driver = Lookup(_driver->Kind).Create();
	}
}

void SnesTurboAudio::Snapshot()
{
	if(!_player) _player = std::make_unique<Spc>(_live._console, true);
	if(_driver->Kind == Protocol::Ikum) {
		_ikum = std::make_unique<IkumSequencer>(_live._console, _live._clockRatio);
	}
	Spc& spc = *_player;
	spc._state = _live._state;
	spc._pendingCpuRegUpdate = _live._pendingCpuRegUpdate;
	spc._opCode = _live._opCode;
	spc._opStep = _live._opStep;
	spc._opSubStep = _live._opSubStep;
	spc._operandA = _live._operandA;
	spc._operandB = _live._operandB;
	spc._tmp1 = _live._tmp1;
	spc._tmp2 = _live._tmp2;
	spc._tmp3 = _live._tmp3;
	memcpy(spc._ram, _live._ram, Spc::SpcRamSize);
	spc._dsp->CopyPlaybackState(*_live._dsp);
	_driver->ClearPlayback();
	_driver->OnSnapshot();
	_driver->Playing = _active;
	_driver->Synchronize = false;
	_liveCycle = _target = spc._state.Cycle;
	_fraction = 0;
	_matchedSamples = 0;
}

void SnesTurboAudio::Write(uint8_t port, uint8_t value)
{
	const auto& state = _live._state;
	bool sender = false;
	if(!port && state.RomEnabled && state.PC < 0xFFC0) {
		const auto& cpu = _live._console->GetCpu()->GetState();
		sender = cpu.K == 0xC5 && cpu.PC == 0x056A && cpu.D == 0x1F00 &&
			!memcmp(_live._memoryManager->DebugGetWorkRam() + 0x1FF0, "IKUM0507", 8);
	}
	auto input = _analysis->Observe(state, port, value, sender, _analyze,
		_driver ? _driver->Kind : Protocol::Count);
	if(_ikum) {
		static_cast<Ikum&>(*_driver).Stream(input, *_ikum, *_player,
			_live._memoryManager->DebugGetWorkRam(), _target + (state.Cycle - _liveCycle));
	} else if(_driver) {
		// FrameEcho sends its clock on every video frame, even during
		// verification. Mirror those writes at the same SPC cycle so
		// that the independent RAM and PCM checks remain meaningful.
		if(!_verified && _player && _driver->Kind == Protocol::FrameEcho) {
			_player->CpuWriteRegister(port, value);
		}
		_driver->Write(input);
	}
}

void SnesTurboAudio::Verify()
{
	// Verify playback at the original clock before accepting a
	// protocol. Compare both stereo channels and the resulting SPC RAM.
	if(_driver->Wrote || !_player) {
		// Mirrored writes may already have produced part of this buffer.
		if(_player) _player->_dsp->ResetOutput();
		Snapshot();
		return;
	}
	_liveCycle = _live._state.Cycle;
	_player->RunTo(_liveCycle);
	Dsp& dsp = *_player->_dsp;
	auto count = dsp.GetSampleCount();
	const auto* pcm = dsp.GetSamples();
	if(count != _live._dsp->GetSampleCount() || memcmp(pcm, _live._dsp->GetSamples(), count * sizeof(int16_t)) ||
		_player->_state.PC != _live._state.PC || memcmp(_live._ram, _player->_ram, Spc::SpcRamSize)) {
		Reject();
		return;
	}
	if(std::any_of(pcm, pcm + count, [](int16_t v) { return v != 0; })) _matchedSamples += count / 2;
	dsp.ResetOutput();
	if(_matchedSamples < Spc::SpcSampleRate / 4 || !_driver->Matched()) return;
	_verified = true;
	auto profile = Profile(_driver->Kind);
	if(profile != _savedProfile) {
		NesTurboAudioSaveOptions options;
		options.ExpectedHash = &_generation;
		auto generation = NesTurboAudioStorage(_hash).Save(profile, {}, options);
		if(generation.empty()) {
			MessageManager::Log("[SNES Turbo] Could not save audio profile");
		} else {
			_generation = generation;
			_savedProfile = profile;
			MessageManager::DisplayMessage("SNES Turbo", "Normal-speed audio profile ready");
		}
	}
	Stop();
}

bool SnesTurboAudio::Advance(uint64_t target)
{
	auto run = [&](uint64_t at) { _player->RunTo(at); };
	if(_ikum) return _ikum->Advance(_player->_state, target, run);
	if(_driver->Kind == Protocol::FrameEcho) {
		return static_cast<FrameEcho&>(*_driver).AdvanceClock(_player->_state, target, run);
	}
	return _driver->Advance(_player->_state, target, CommandTimeout, run);
}

Dsp* SnesTurboAudio::FinishBuffer()
{
	auto* native = _live._dsp.get();
	const auto& state = _live._state;
	uint64_t now = state.Cycle;
	if(!_live._enabled || (_player && (now < _liveCycle || now - _liveCycle > 100000))) {
		Stop();
		_analysis->ResetProbe();
		return native;
	}
	if(_driver) _driver->EndFrame(state);

	// Observe alternatives independently of the cached protocol. Never
	// downgrade a healthy specific driver on a generic Echo match.
	if(_analyze) {
		auto candidate = _analysis->Candidate(state, CommandTimeout, UploadTimeout);
		if(candidate && (!_driver || !DriverReady() || _analysis->Prefer(*candidate, *_driver, state))) {
			if(_driver) {
				Reject();
				if(_analysis->Exhausted()) return native;
			}
			_driver = std::move(candidate);
			_verified = false;
		}
	}
	if(!_driver) return native;
	bool ready = DriverReady();
	if(_driver->Invalid || _driver->TimedOut(now, CommandTimeout, UploadTimeout)) {
		// Boot and restores can begin partway through an unrelated upload.
		// Discard incomplete packets without charging an idle player.
		if(_player) Reject();
		else if(_verified) _driver = Lookup(_driver->Kind).Create();
		else _driver.reset();
	} else if(!ready) {
		if(_active) Reject();
		else Stop();
	} else if(_active) {
		uint64_t elapsed = (now - _liveCycle) * 100 + _fraction;
		_liveCycle = now;
		_target += elapsed / _speed;
		_fraction = elapsed % _speed;
		if(Advance(_target)) {
			if(_driver->Synchronize && _driver->CanSync(state)) {
				Snapshot();
				_driver->WatchSong();
			} else if(!_driver->CheckSong(native->GetSamples(), native->GetSampleCount(),
				_player->_dsp->GetSamples(), _player->_dsp->GetSampleCount(), Spc::SpcSampleRate)) {
				Reject();
				return native;
			}
			_driver->Wrote = false;
			return _player->_dsp.get();
		}
		Reject();
	} else if(!_verified && _analyze && _driver->CanVerify(state)) {
		Verify();
	} else if(_player) {
		Stop();
	}
	if(_driver) _driver->Wrote = false;
	return native;
}
