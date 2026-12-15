#include "pch.h"
#include "SNES/SnesTurboAudio.h"
#include "SNES/Spc.h"
#include "SNES/DSP/Dsp.h"
#include "NES/NesTurboAudioStorage.h"
#include "Shared/MessageManager.h"

namespace
{
	// SPC ticks are counted in half-cycles, at 64 ticks per DSP sample.
	constexpr uint64_t TicksPerSecond = Spc::SpcSampleRate * 64;
	constexpr uint64_t CommandTimeout = TicksPerSecond / 3;
	constexpr uint64_t UploadTimeout = 4 * TicksPerSecond;
}

SnesTurboAudio::SnesTurboAudio(Spc& live, string hash) : _live(live), _hash(std::move(hash))
{
	NesTurboAudioStorage storage(_hash);
	_generation = storage.Generation();
	_verified = storage.IsValid() && storage.Profile() == Profile();
}

SnesTurboAudio::~SnesTurboAudio() = default;

string SnesTurboAudio::Profile() const
{
	// Store the validated protocol, never SPC RAM, music or save data.
	return "MesenSnesTurboAudio1\n" + _hash + "\nEchoPort0 WordPorts23 ReleaseZero\n";
}

void SnesTurboAudio::Configure(unsigned speed, bool analyze, bool playback)
{
	if(_speed != speed) _fraction = 0;
	_speed = speed;
	if(_analyze != analyze && !_verified) {
		_echoes = _dataWords = 0;
		_sawTransfer = false;
		Stop();
	}
	_analyze = analyze;
	if(_active && !playback) Stop();
	// Once started, keep the same song position on returning to 1x.
	if(!_player && _verified && playback && speed > 100 && !_live._state.RomEnabled &&
		!_upload && !_pending.Id && !_written && !_unsupported) {
		Snapshot();
		_active = true;
	}
}

void SnesTurboAudio::Stop()
{
	_player.reset();
	_commands.clear();
	_phase = Phase::Ready;
	_active = false;
	_matchedSamples = 0;
}

void SnesTurboAudio::Snapshot()
{
	if(!_player) _player = std::make_unique<Spc>(_live._console, true);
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
	_phase = Phase::Ready;
	_commands.clear();
	_liveCycle = _target = spc._state.Cycle;
	_fraction = 0;
	_synchronize = false;
	_matchedSamples = 0;
}

void SnesTurboAudio::Write(uint8_t port, uint8_t value)
{
	_lastWrite = _live._state.Cycle;
	_wrote = true;
	if(port) {
		_written |= 1 << port;
		return;
	}
	const auto& state = _live._state;
	const uint8_t ack = state.OutputReg[0];
	const uint8_t mask = _written;
	_written = 0;

	// Music and sample transfers send consecutive word tokens. Token
	// zero can occur in the middle of the data, so require the explicit
	// port-1/port-0 release and an echo of the final token.
	bool word = mask == 0x0C && ack == _token && value == uint8_t(_token + 1);
	if(word && _analyze && !_verified && _dataWords < 32) ++_dataWords;
	if(!_upload && (word || (value && _pending.Id))) {
		_upload = true;
		_uploadStart = _lastWrite;
	}
	if(_upload) {
		if(!value && mask == 2 && !state.NewCpuRegs[1] && ack == _token) {
			_sawTransfer |= _dataWords >= 16;
			_dataWords = 0;
			_upload = false;
			_synchronize = true;
		}
		_pending = {};
		_token = value;
		return;
	}
	_token = value;
	if(value) {
		// Capture the latched arguments before the driver clears them.
		if(!(mask & 2) || ack == value) {
			_unsupported = true;
			return;
		}
		_pending.Id = value;
		std::copy_n(state.NewCpuRegs + 1, 3, _pending.Args.begin());
	} else if(_pending.Id) {
		if(ack != _pending.Id || (mask && (mask != 2 || state.NewCpuRegs[1]))) {
			_unsupported = true;
		} else {
			if(_analyze && !_verified && _echoes < 2) ++_echoes;
			if(_active && !_synchronize) {
				_pending.ClearArgument = mask == 2;
				if(_commands.size() < 32) _commands.push_back(_pending);
				else _unsupported = true;
			}
		}
		_pending = {};
	} else if(mask) {
		_unsupported = true;
	}
}

void SnesTurboAudio::Verify()
{
	// Prove autonomous playback at the original clock before accepting a
	// protocol. Compare both stereo channels and the resulting SPC RAM.
	if(_wrote || !_player) {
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
		Stop();
		return;
	}
	if(std::any_of(pcm, pcm + count, [](int16_t v) { return v != 0; })) _matchedSamples += count / 2;
	dsp.ResetOutput();
	if(_matchedSamples < Spc::SpcSampleRate / 4) return;
	_verified = true;
	NesTurboAudioSaveOptions options;
	options.ExpectedHash = &_generation;
	if(NesTurboAudioStorage(_hash).Save(Profile(), {}, options).empty()) {
		MessageManager::Log("[SNES Turbo] Could not save audio profile");
	} else {
		MessageManager::DisplayMessage("SNES Turbo", "Normal-speed audio profile ready");
	}
	Stop();
}

bool SnesTurboAudio::Advance(uint64_t target)
{
	// Commands are ordered, but each handshake runs at the player's
	// clock. Never overwrite a strobe before this SPC has consumed it.
	auto& spc = *_player;
	auto& state = spc._state;
	auto setPort = [&](unsigned port, uint8_t value) {
		state.NewCpuRegs[port] = state.CpuRegs[port] = value;
	};
	while(state.Cycle < target && !_commands.empty()) {
		auto& cmd = _commands.front();
		if(_phase == Phase::Ready) {
			_phaseStart = state.Cycle;
			for(int i = 0; i < 3; ++i) setPort(i + 1, cmd.Args[i]);
			setPort(0, cmd.Id);
			_phase = Phase::Acknowledge;
		}
		if(_phase == Phase::Acknowledge && state.OutputReg[0] == cmd.Id) {
			if(cmd.ClearArgument) setPort(1, 0);
			setPort(0, 0);
			_phase = Phase::Release;
		}
		if(_phase == Phase::Release && !state.OutputReg[0]) {
			_commands.pop_front();
			_phase = Phase::Ready;
			continue;
		}
		if(state.Cycle - _phaseStart > CommandTimeout || state.StopState != SnesCpuStopState::Running) return false;
		spc.RunTo(std::min(target, state.Cycle + 16));
	}
	spc.RunTo(target);
	return state.StopState == SnesCpuStopState::Running;
}

Dsp* SnesTurboAudio::FinishBuffer()
{
	auto* native = _live._dsp.get();
	uint64_t now = _live._state.Cycle;
	if((_upload && now - _uploadStart > UploadTimeout) ||
		((_pending.Id || _written || _upload) && now - _lastWrite > CommandTimeout)) {
		_pending = {};
		_written = _token = _dataWords = 0;
		_upload = false;
		_unsupported = true;
	}
	if(_unsupported || !_live._enabled || _live._state.RomEnabled ||
		(_player && (now < _liveCycle || now - _liveCycle > 100000))) {
		_unsupported = false;
		Stop();
	} else if(_active) {
		uint64_t elapsed = (now - _liveCycle) * 100 + _fraction;
		_liveCycle = now;
		_target += elapsed / _speed;
		_fraction = elapsed % _speed;
		if(Advance(_target)) {
			// Finish this buffer with the old song. At the transfer boundary
			// adopt the new instruments and driver for the next buffer.
			if(_synchronize) Snapshot();
			_wrote = false;
			return _player->_dsp.get();
		}
		Stop();
	} else if(!_verified && _analyze && !_upload && !_pending.Id && !_written && (_sawTransfer || _echoes >= 2)) {
		Verify();
	} else if(_player) {
		// Do not compare across an incomplete command or upload.
		Stop();
	}
	_wrote = false;
	return native;
}
