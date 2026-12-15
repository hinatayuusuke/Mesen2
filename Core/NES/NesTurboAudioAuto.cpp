#include "pch.h"
#include "NES/NesTurboAudioAuto.h"
#include "NES/APU/NesApu.h"
#include "NES/NesConsole.h"
#include "NES/NesCpu.h"
#include "NES/NesTurboAudioAnalysis.h"
#include "Shared/Audio/SoundMixer.h"
#include "Shared/BaseControlDevice.h"
#include "Shared/BaseControlManager.h"
#include "Shared/CheatManager.h"
#include "Shared/Emulator.h"
#include "Shared/EmuSettings.h"
#include "Shared/Interfaces/IAudioDevice.h"
#include "Shared/Interfaces/IInputProvider.h"
#include "Shared/MessageManager.h"
#include "Shared/RewindManager.h"
#include "Shared/Video/VideoRenderer.h"
#include "Utilities/Serializer.h"

namespace
{
	bool IsReplayController(ControllerType type)
	{
		return type == ControllerType::None || type == ControllerType::NesController;
	}

	bool CanExtendVrcPlayback(const NesTurboAudioProfile& current, const NesTurboAudioProfile& next)
	{
		// A new song or effect might only be observed after leaving the title.
		// Add verified requests without replacing the playing CPU or invalidating
		// per-call input snapshots. Changes to the driver itself must still wait.
		if(!current.IsVrc() || current.Mapper != next.Mapper ||
			current.AlternateUpdate != next.AlternateUpdate || current.Entry != next.Entry || current.EntryOffset != next.EntryOffset ||
			current.ProgramHash != next.ProgramHash || current.Inputs != next.Inputs ||
			current.OutputBlock || next.OutputBlock || !current.HasDmcWindow() || !next.HasDmcWindow() ||
			current.DmcWindowStart() != next.DmcWindowStart()) {
			return false;
		}
		auto includes = [](const auto& before, const auto& after) {
			return std::includes(after.begin(), after.end(), before.begin(), before.end());
		};
		return includes(current.Commands, next.Commands) && includes(current.SharedRam, next.SharedRam);
	}

	bool SamePlayback(const NesTurboAudioProfile& a, const NesTurboAudioProfile& b)
	{
		bool sameOutput = a.OutputBlock.has_value() == b.OutputBlock.has_value() &&
			(!a.OutputBlock || (a.OutputBlock->Start == b.OutputBlock->Start && a.OutputBlock->End == b.OutputBlock->End));
		return a.Mapper == b.Mapper && a.AlternateUpdate == b.AlternateUpdate && a.Entry == b.Entry && a.EntryOffset == b.EntryOffset && a.Banks == b.Banks &&
			a.Inputs == b.Inputs && a.Commands == b.Commands && a.DirectWrites == b.DirectWrites &&
			a.SharedRam == b.SharedRam && a.DmcPrgBank == b.DmcPrgBank && sameOutput;
	}

	class ReplayInput final : public IInputProvider
	{
	public:
		const vector<ControllerData>* Inputs = nullptr;

		bool SetInput(BaseControlDevice* device) override
		{
			if(Inputs) {
				for(const auto& input : *Inputs) {
					if(input.Port == device->GetPort() && input.Type == device->GetControllerType()) {
						device->SetRawState(input.State);
						break;
					}
				}
			}
			return true;
		}
	};

	class ReplayAudio final : public IAudioDevice
	{
	public:
		ReplayAudio(NesConsole& console, uint32_t speed) : _console(console), _framesPerBuffer((speed + 99) / 100) {}
		uint32_t CompensatedSamples = 0;
		bool Audible = false;
		bool SteadySampleRate = true;

		void PlayBuffer(int16_t* pcm, uint32_t samples, uint32_t sampleRate, bool stereo) override
		{
			if(_console.UsesNesTurboAudio()) {
				CompensatedSamples += samples;
				Audible |= std::any_of(pcm, pcm + (stereo ? 2 : 1) * samples, [](int16_t sample) { return sample != 0; });
				// The isolated APU emits one NTSC audio frame per callback.
				SteadySampleRate &= std::abs(int64_t(samples) * 60 - sampleRate) <= sampleRate / 50;
			}
		}

		const char* CheckFrame(bool dmcFallback, bool tonal, bool dmcPlayback)
		{
			const uint32_t stops = std::exchange(_stops, 0);
			if(dmcPlayback && (dmcFallback || (stops && _previousSamples))) {
				return "DMC-capable compensation interrupted the audio stream";
			}
			if(dmcFallback) {
				_waitingForResume = true;
				_resumeFrames = 0;
				_dmcStops += stops;
				if(_dmcStops > 1) {
					return "repeated audio resets during DMC playback";
				}
			} else {
				_dmcStops = 0;
				if(_console.UsesNesTurboAudio()) {
					_waitingForResume = false;
				} else if(_waitingForResume && tonal && ++_resumeFrames >= _framesPerBuffer) {
					return "audio compensation did not resume after DMC playback";
				}
			}

			if(!_console.UsesNesTurboAudio() || CompensatedSamples != _previousSamples || stops) {
				_framesWithoutSamples = 0;
			} else if(++_framesWithoutSamples >= _framesPerBuffer) {
				return "missing compensated audio buffer";
			}
			_previousSamples = CompensatedSamples;
			return nullptr;
		}

		void Stop() override { ++_stops; }
		void Pause() override {}
		void ProcessEndOfFrame() override {}
		string GetAvailableDevices() override { return {}; }
		void SetAudioDevice(string) override {}
		AudioStatistics GetStatistics() override { return {}; }

	private:
		NesConsole& _console;
		const uint32_t _framesPerBuffer;
		uint32_t _stops = 0;
		uint32_t _dmcStops = 0;
		uint32_t _resumeFrames = 0;
		uint32_t _framesWithoutSamples = 0;
		uint32_t _previousSamples = 0;
		bool _waitingForResume = false;
	};
}

NesTurboAudioAuto::NesTurboAudioAuto(NesConsole& console, const vector<uint8_t>& rom, const string& filename)
	: _console(console), _rom(rom.data(), rom.size(), filename)
{
}

NesTurboAudioAuto::~NesTurboAudioAuto()
{
	if(_job && _console.GetEmulator()->GetSettings()->CheckFlag(EmulationFlags::NesAutoAudio)) {
		_job->Cancelled.store(true);
	}
	if(_worker.valid()) {
		_worker.wait();
	}
}

void NesTurboAudioAuto::Interrupt()
{
	if(_job) {
		_job->Cancelled.store(true);
	}
	if(_console.GetEmulator()->GetSettings()->CheckFlag(EmulationFlags::NesAutoAudio)) {
		_queued.reset();
		_suspendedWindow.reset();
	}
	ClearCapture();
}

void NesTurboAudioAuto::Suspend()
{
	// Cancel even a verified job if its archive has not been published yet.
	// Resume from its recorded window when analysis is enabled again.
	if(!CollectWorker(true) && _job->Pause()) {
		_suspendedWindow = _activeWindow;
	}
	if(_eventFrame && !_queued) {
		QueueWindow();
	}
	ClearCapture();
}

void NesTurboAudioAuto::ClearCapture()
{
	_recording = false;
	_checkpoints.clear();
	_frames.clear();
	_eventFrame.reset();
	_lastAttempt.clear();
	_sharedWriters.clear();
	_playbackFailed = false;
}

void NesTurboAudioAuto::BeginFrame()
{
	auto* emu = _console.GetEmulator();
	if(_deferredProfile && !_console.UsesNesTurboAudio()) {
		InstallProfile(*_deferredProfile);
		_deferredProfile.reset();
	}
	if(!emu->GetSettings()->CheckFlag(EmulationFlags::NesAutoAudio)) {
		CollectWorker(true);
		return;
	}
	const auto& config = _console.GetNesConfig();
	if(_console.GetRegion() != ConsoleRegion::Ntsc ||
		emu->IsRunAheadFrame() || emu->GetSettings()->GetEmulationConfig().RunAheadFrames != 0 ||
		emu->GetRewindManager()->IsRewinding() || emu->GetCheatManager()->HasCheats<CpuType::Nes>() ||
		emu->IsDebugging() || emu->GetSoundMixer()->IsRecording() || emu->GetVideoRenderer()->IsRecording() ||
		!IsReplayController(config.Port1.Type) || !IsReplayController(config.Port2.Type) ||
		// The ASCII Turbo File has no user input. Its RAM and bit position
		// are restored with the controller state in each replay checkpoint.
		(config.ExpPort.Type != ControllerType::None && config.ExpPort.Type != ControllerType::AsciiTurboFile)) {
		if(!_checkpoints.empty() || _worker.valid() || _queued) {
			Interrupt();
		}
		return;
	}

	UpdateWorker();
	if(_historyFull) {
		return;
	}
	uint32_t number = emu->GetFrameCount();
	if(!_frames.empty() && number != _frames.back().Number + 1) {
		Interrupt();
	}
	if(_checkpoints.empty() || number - _checkpoints.back().Number >= CheckpointInterval) {
		Serializer serializer(emu->GetSettings()->GetVersion(), true);
		serializer.Stream(_console, "");
		std::ostringstream state;
		serializer.SaveTo(state, 0);
		_checkpoints.push_back({ number, config, _console._nextFrameOverclockDisabled, state.str(),
			_console.GetControlManager()->GetPortStates() });
	}
	_frame = {};
	_frame.Number = number;
	_recording = true;
}

void NesTurboAudioAuto::RecordInput(vector<shared_ptr<BaseControlDevice>> devices)
{
	if(!_recording) {
		return;
	}
	for(const auto& device : devices) {
		if(device->GetPort() < 2) {
			_frame.Inputs.push_back({ device->GetControllerType(), device->GetRawState(), device->GetPort() });
		}
	}
}

void NesTurboAudioAuto::HashWrite(uint64_t& hash, uint64_t cycle, uint16_t address, uint8_t value)
{
	hash = (hash ^ cycle) * 1099511628211ull;
	hash = (hash ^ (address << 8 | value)) * 1099511628211ull;
}

void NesTurboAudioAuto::RecordKey(uint64_t key)
{
	if(_covered.count(key) || _frame.Keys.size() >= 16 ||
		std::find(_frame.Keys.begin(), _frame.Keys.end(), key) != _frame.Keys.end()) {
		return;
	}
	auto retry = _lastAttempt.find(key);
	if(retry != _lastAttempt.end() && _frame.Number - retry->second < RetryFrames) {
		return;
	}
	_frame.Keys.push_back(key);
	if(!_eventFrame) {
		_eventFrame = _frame.Number;
	}
}

void NesTurboAudioAuto::ObserveWrite(uint16_t address, uint8_t value)
{
	if(!_recording) {
		return;
	}
	if(NesTurboAudio::IsSoundWrite(address, _console.HasVrc6Audio())) {
		HashWrite(_frame.AudioHash, _console.GetMasterClock(), address, value);
		_frame.TonalWrites |= address <= 0x400f || address >= 0x9000;
		if(address == 0x4015 && (value & 0x10)) {
			_frame.DmcWrites = true;
			if(_console._turboAudio && _console._turboAudio->_profile.Mapper != NesAudioMapper::Mmc3 && !_console._turboAudio->_profile.DmcPrgBank) {
				RecordKey(DmcUpgrade);
			}
		}
		if(address >= 0x4000 && address <= 0x400f && (address & 3) == 3) {
			_frame.KeyedChannels |= 1 << ((address - 0x4000) >> 2);
		}
		auto pc = _console.GetCpu()->GetState().PC;
		auto offset = _console.GetMapper()->GetAbsoluteAddress(static_cast<uint16_t>(pc - 1)).Address;
		if(offset >= 0 && pc >= 0x8000) {
			// Include enable/disable transitions but group normal note values by their writer.
			RecordKey((uint64_t(offset) << 24) | (uint64_t(address) << 8) | (address == 0x4015 ? value : 0));
		}
	} else if(_console._turboAudio && NesTurboAudio::IsDriverRam(address, _console._turboAudio->_profile.Banked())) {
		address = NesTurboAudio::NormalizeRamAddress(address);
		const auto& profile = _console._turboAudio->_profile;
		if(std::binary_search(profile.Inputs.begin(), profile.Inputs.end(), address)) {
			uint16_t pc = _console.GetCpu()->GetState().PC;
			int32_t writer = _console.GetMapper()->GetAbsoluteAddress(static_cast<uint16_t>(pc - 1)).Address;
			if(writer >= 0 && pc >= 0x8000) {
				RecordKey(RamInputWriter | (uint64_t(writer) << 16) | address);
			}
		}
		if(!value) {
			return;
		}
		const auto& shared = profile.SharedRam;
		bool known = std::binary_search(shared.begin(), shared.end(), address);
		bool adjacent = address != 0 && std::binary_search(shared.begin(), shared.end(), address - 1);
		if(known || adjacent) {
			auto pc = _console.GetCpu()->GetState().PC;
			int32_t writer = _console.GetMapper()->GetAbsoluteAddress(static_cast<uint16_t>(pc - 1)).Address;
			if(writer >= 0 && (!profile.Banked() ||
				static_cast<uint32_t>(writer) / profile.PrgBankSize() != profile.EntryOffset / profile.PrgBankSize())) {
				if(known && _sharedWriters.size() < NesTurboAudioProfile::MaxInputs) {
					_sharedWriters.insert(writer);
				}
				if(known || _sharedWriters.count(writer)) {
					RecordKey((1ull << 63) | (uint64_t(address) << 8) | value);
				}
			}
		}
	}
}

void NesTurboAudioAuto::ObserveInstruction(uint16_t address)
{
	if(!_recording) {
		return;
	}
	const auto& profile = _console._turboAudio->_profile;
	if(profile.Uses8kBanks() && profile.IsUpdateAddress(address) &&
		profile.IsUpdate({ address, static_cast<uint32_t>(_console.GetMapper()->GetAbsoluteAddress(address).Address) })) {
		auto banks = NesTurboAudio::GetPrgBanks(*_console.GetMapper());
		if(!std::binary_search(profile.Banks.begin(), profile.Banks.end(), banks)) {
			// A new mapping can change the music data while keeping all the APU writers.
			uint64_t key = 0;
			for(uint32_t bank : banks) {
				key = (key << 8) | (bank / profile.PrgBankSize());
			}
			RecordKey(PrgMapping | key);
		}
	}
	const auto& commands = profile.Commands;
	auto match = std::lower_bound(commands.begin(), commands.end(), NesTurboAudioProfile::Routine{ address, 0 });
	if(match != commands.end() && match->first == address) {
		auto offset = _console.GetMapper()->GetAbsoluteAddress(address).Address;
		if(offset >= 0 && std::binary_search(match, commands.end(),
			NesTurboAudioProfile::Routine{ address, static_cast<uint32_t>(offset) })) {
			RecordKey((1ull << 62) | (uint64_t(offset) << 8) | _console.GetCpu()->GetState().A);
		}
	}
}

void NesTurboAudioAuto::EndFrame()
{
	if(!_recording) {
		return;
	}
	if((_frame.KeyedChannels & (_frame.KeyedChannels - 1)) != 0) {
		RecordKey((1ull << 61) | _frame.KeyedChannels);
	}
	if(_frame.TonalWrites && _console._turboAudio && !_console._turboAudio->_profile.Inputs.empty()) {
		RecordKey(RamRecheck);
	}
	bool failed = _console._turboAudio &&
		(_console._turboAudio->_invalidProgram || _console._turboAudio->_recoverableFallback);
	if(failed && !_playbackFailed) {
		// An unsupported execution path warrants a fresh window even when every
		// individual APU writer was already seen in another scene.
		_eventFrame = _frame.Number;
		_queued.reset();
		_frame.Keys.push_back(PlaybackFailure);
	}
	_playbackFailed = failed;
	_recording = false;
	uint32_t number = _frame.Number;
	_frames.push_back(std::move(_frame));
	while(!_checkpoints.empty() && number - _checkpoints.front().Number >= HistoryFrames) {
		_checkpoints.pop_front();
	}
	while(!_frames.empty() && (_checkpoints.empty() || _frames.front().Number < _checkpoints.front().Number)) {
		_frames.pop_front();
	}
	if(_eventFrame && !_queued && number - *_eventFrame >= (_console._turboAudio ? 100 : 210)) {
		QueueWindow();
	}
}

void NesTurboAudioAuto::QueueWindow()
{
	uint32_t event = *_eventFrame;
	_eventFrame.reset();
	if(_checkpoints.empty() || _checkpoints.front().Number > event) {
		return;
	}
	auto checkpoint = _checkpoints.begin();
	for(auto it = std::next(checkpoint); it != _checkpoints.end() && it->Number + CheckpointInterval <= event; ++it) {
		checkpoint = it;
	}
	Window window;
	window.Start = *checkpoint;
	for(const auto& frame : _frames) {
		if(frame.Number >= checkpoint->Number) {
			window.Frames.push_back(frame);
			for(auto key : frame.Keys) {
				if(window.Keys.size() < MaxKeys && (key == PlaybackFailure || !_covered.count(key)) &&
					std::find(window.Keys.begin(), window.Keys.end(), key) == window.Keys.end()) {
					window.Keys.push_back(key);
				}
			}
		}
	}
	if(window.Keys.empty()) {
		return;
	}
	if(_lastAttempt.size() + window.Keys.size() > MaxKeys) {
		_lastAttempt.clear();
	}
	for(auto key : window.Keys) {
		_lastAttempt[key] = _frames.back().Number;
	}
	_queued = std::move(window);
}

const NesTurboAudioProfile* NesTurboAudioAuto::LatestProfile() const
{
	if(_deferredProfile) {
		return &*_deferredProfile;
	}
	return _console._turboAudio ? &_console._turboAudio->_profile : nullptr;
}

void NesTurboAudioAuto::InstallProfile(const NesTurboAudioProfile& profile)
{
	auto audio = std::unique_ptr<NesTurboAudio>(new NesTurboAudio(_console, profile));
	if(auto* previous = _console._turboAudio.get()) {
		audio->_dmc = previous->_dmc;
		previous->Reset();
	}
	_console._turboAudio = std::move(audio);
}

bool NesTurboAudioAuto::CollectWorker(bool preservePlayback)
{
	if(!_worker.valid()) {
		return true;
	}
	if(_worker.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
		return false;
	}
	auto result = _worker.get();
	_activeWindow.reset();
	const auto* previous = LatestProfile();
	if(result.PreviousHash != (previous ? previous->FileHash : string{})) {
		return true;
	}
	_historyFull = result.Status == TurboAudioResult::VerificationHistoryFull;
	if(result.Status != TurboAudioResult::Registered && result.Status != TurboAudioResult::Extended) {
		return true;
	}

	_coverageHash = result.Profile.FileHash;
	const bool verifiedDmc = result.Profile.DmcPrgBank.has_value();
	auto* audio = _console._turboAudio.get();
	if(audio && !audio->_invalidProgram &&
		(SamePlayback(audio->_profile, result.Profile) || CanExtendVrcPlayback(audio->_profile, result.Profile))) {
		audio->_profile = std::move(result.Profile);
		_deferredProfile.reset();
	} else if(audio && audio->IsActive() && (preservePlayback || audio->_profile.Uses8kBanks())) {
		// Replacing a running banked driver reloads music from the faster game
		// clock. Keep the verified update for the next inactive frame instead.
		_deferredProfile = std::move(result.Profile);
	} else {
		InstallProfile(result.Profile);
		_deferredProfile.reset();
	}
	_covered = std::move(result.Coverage);
	MessageManager::Log(verifiedDmc ?
		"[Turbo audio] Automatic DMC profile verified at 2x, 3x and 4x" :
		"[Turbo audio] Automatic profile verified at 2x, 3x and 4x");
	if(result.Status == TurboAudioResult::Registered) {
		MessageManager::DisplayMessage("NES Turbo", "Normal-speed audio profile ready");
	}
	return true;
}

void NesTurboAudioAuto::UpdateWorker()
{
	const auto* previous = LatestProfile();
	const string hash = previous ? previous->FileHash : string{};
	if(_coverageHash != hash) {
		LoadCoverage(hash);
	}
	if(!CollectWorker(false) || _historyFull) {
		return;
	}
	auto window = std::move(_suspendedWindow);
	if(!window && _queued) {
		window = std::make_shared<Window>(std::move(*_queued));
		_queued.reset();
	}
	if(!window || std::none_of(window->Keys.begin(), window->Keys.end(), [this](auto key) {
		return key == PlaybackFailure || !_covered.count(key);
	})) {
		return;
	}
	previous = LatestProfile();
	_activeWindow = std::move(window);
	_job = std::make_shared<Job>();
	_worker = std::async(std::launch::async, Analyze, _rom, _activeWindow,
		previous ? std::optional<NesTurboAudioProfile>(*previous) : std::nullopt, _covered, _job);
}

void NesTurboAudioAuto::LoadCoverage(const string& hash)
{
	_coverageHash = hash;
	_covered.clear();
	_historyFull = false;
	if(!hash.empty()) {
		NesTurboAudioStorage storage(_console._turboAudioImageHash);
		if(storage.Generation() == hash) {
			_covered = storage.ReadCoverage();
		}
	}
}

bool NesTurboAudioAuto::Replay(NesConsole& console, const Window& window, const std::atomic_bool& cancelled,
	NesTurboAudioAnalysis* analysis, const NesTurboAudioProfile* profile, uint32_t speed)
{
	auto* emu = console.GetEmulator();
	Serializer restore(emu->GetSettings()->GetVersion(), false);
	std::istringstream state(window.Start.State);
	if(!restore.LoadFrom(state)) {
		return false;
	}
	emu->GetSettings()->GetEmulationConfig().EmulationSpeed = speed;
	restore.Stream(console, "");
	console._nextFrameOverclockDisabled = window.Start.OverclockDisabled;
	if(restore.HasError()) {
		return false;
	}
	emu->GetSoundMixer()->StopAudio(true);
	if(profile) {
		console._turboAudio.reset(new NesTurboAudio(console, *profile));
	}
	auto* controls = console.GetControlManager();
	ReplayInput input;
	input.Inputs = &window.Start.Inputs;
	for(const auto& device : controls->GetControlDevices()) {
		input.SetInput(device.get());
	}
	controls->RegisterInputProvider(&input);
	ReplayAudio output(console, speed);
	emu->GetSoundMixer()->RegisterAudioDevice(&output);
	console.GetMemoryManager()->SetAudioTrace(analysis);
	uint32_t tonal = 0, compensated = 0;
	bool dmcPlayback = profile && profile->DmcPrgBank.has_value();
	bool dmcExpected = false;
	bool matches = true;
	for(const auto& frame : window.Frames) {
		if(cancelled.load() || emu->GetFrameCount() != frame.Number) {
			matches = false;
			break;
		}
		uint64_t hash = InitialHash;
		console._audioReplayHash = &hash;
		input.Inputs = &frame.Inputs;
		// On VRC4 the reset command can also be the stop command used at
		// scene transitions. Keep it in the recording for verification.
		bool traceFrame = analysis && (window.Start.Number > 1 || frame.Number >= 32 ||
			NesTurboAudio::MapperKind(console.GetMapper()) == NesAudioMapper::Vrc4);
		if(traceFrame) {
			analysis->BeginFrame();
		}
		console.RunFrame();
		if(traceFrame) {
			analysis->EndFrame();
		}
		console._audioReplayHash = nullptr;
		if(hash != frame.AudioHash || (profile && console._turboAudio->_invalidProgram)) {
			matches = false;
			break;
		}
		bool dmcFallback = profile && console._turboAudio->_dmc.FallingBack;
		if(profile) {
			if(const char* error = output.CheckFrame(dmcFallback, frame.TonalWrites, dmcPlayback)) {
				MessageManager::Log("[Turbo audio] " + string(error) + " at game frame " + std::to_string(frame.Number));
				matches = false;
				break;
			}
		}
		// A VRC6 percussion hit late in a passage may not yet be due at
		// normal tempo. The 1x trace already checks every DMA byte. Require
		// actual playback here when the audio clock has reached that hit.
		if(!profile || !profile->IsVrc6() ||
			(uint64_t(frame.Number - window.Start.Number) + 1) * speed <= window.Frames.size() * 100) {
			dmcExpected |= frame.DmcWrites;
		}
		if((frame.TonalWrites || (dmcPlayback && frame.DmcWrites)) && !dmcFallback &&
			(dmcPlayback || !console.GetApu()->IsDmcSamplePlaying())) {
			++tonal;
			compensated += console.UsesNesTurboAudio();
		}
	}
	console.GetMemoryManager()->SetAudioTrace(nullptr);
	controls->UnregisterInputProvider(&input);
	emu->GetSoundMixer()->RegisterAudioDevice(nullptr);
	return matches && (!dmcPlayback ||
		(output.SteadySampleRate && (!dmcExpected || console._turboAudio->_dmcBytesPlayed != 0))) &&
		(!profile || (tonal && compensated * 5 >= tonal * 4 && output.Audible &&
		output.CompensatedSamples >= 400));
}

NesTurboAudioAuto::Result NesTurboAudioAuto::Analyze(VirtualFile rom, shared_ptr<const Window> recording, std::optional<NesTurboAudioProfile> previous,
	std::set<uint64_t> coverage, const shared_ptr<Job>& job)
{
	const Window& window = *recording;
	Result result;
	result.PreviousHash = previous ? previous->FileHash : string{};
	const auto& cancelled = job->Cancelled;
	try {
		MessageManager::Log("[Turbo audio] Checking frames " + std::to_string(window.Start.Number) + " through " +
			std::to_string(window.Frames.back().Number));
		Emulator replay;
		if(cancelled.load() || !replay.LoadNesAudioReplay(std::move(rom), window.Start.Config)) {
			return result;
		}
		auto& console = *static_cast<NesConsole*>(replay.GetConsoleUnsafe());
		NesTurboAudioAnalysis analysis(console, console._turboAudioImageHash, console._turboAudioProgramHash,
			NesTurboAudio::GetAudioMapper(console), &cancelled);
		if(!Replay(console, window, cancelled, &analysis, nullptr, 100)) {
			MessageManager::Log("[Turbo audio] Automatic recording did not reproduce the live APU trace");
			return result;
		}
		auto verifyPlayback = [&](const NesTurboAudioProfile& profile) {
			for(uint32_t speed : { 200u, 300u, 400u }) {
				if(!Replay(console, window, cancelled, nullptr, &profile, speed)) {
					MessageManager::Log("[Turbo audio] Automatic playback verification failed at " + std::to_string(speed) + "%");
					return false;
				}
			}
			return !cancelled.load();
		};
		unique_ptr<NesTurboAudioEvidence> evidence;
		result.Status = analysis.Finish(result.Profile, previous ? &*previous : nullptr, verifyPlayback, evidence);
		if(result.Status == TurboAudioResult::Registered || result.Status == TurboAudioResult::Extended) {
			if(coverage.size() < MaxKeys) {
				coverage.insert(RamRecheck);
			}
			for(auto key : window.Keys) {
				if(key != PlaybackFailure && (key != DmcUpgrade || result.Profile.DmcPrgBank) && coverage.size() < MaxKeys) {
					coverage.insert(key);
				}
			}
			if(!result.Profile.Save(console._turboAudioImageHash, { &result.PreviousHash, evidence.get(), &coverage, &cancelled, &job->PublishMutex })) {
				result.Status = TurboAudioResult::SaveFailed;
			}
			result.Coverage = std::move(coverage);
		}
	} catch(const std::exception& error) {
		MessageManager::Log("[Turbo audio] Automatic recording failed: " + string(error.what()));
	}
	return result;
}
