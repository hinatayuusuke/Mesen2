#include "pch.h"
#include "NES/NesTurboAudio.h"
#include "NES/APU/NesApu.h"
#include "NES/NesConsole.h"
#include "NES/NesCpu.h"
#include "NES/NesMemoryManager.h"
#include "NES/NesSoundMixer.h"
#include "NES/RomData.h"
#include "Shared/Audio/SoundMixer.h"
#include "Shared/Emulator.h"
#include "Shared/CheatManager.h"
#include "Shared/EmuSettings.h"
#include "Shared/MessageManager.h"
#include "Shared/RewindManager.h"
#include "Shared/Video/VideoRenderer.h"
#include "Utilities/Serializer.h"
#include "Utilities/sha1.h"

NesTurboAudio::NesTurboAudio(NesConsole& console, const NesTurboAudioProfile& profile)
	: _console(console), _profile(profile)
{
}

NesTurboAudio::~NesTurboAudio() = default;

unique_ptr<NesTurboAudio> NesTurboAudio::Create(NesConsole& console, RomData& romData)
{
	if(auto profile = NesTurboAudioProfile::Find(romData)) {
		if(profile->Banked() && !GetMmc1(console)) {
			return nullptr;
		}
		return unique_ptr<NesTurboAudio>(new NesTurboAudio(console, *profile));
	}
	return nullptr;
}

MMC1* NesTurboAudio::GetMmc1(NesConsole& console)
{
	auto* mapper = dynamic_cast<MMC1*>(console.GetMapper());
	return mapper && mapper->CanReplayAudio() ? mapper : nullptr;
}

NesTurboAudioProfile::PrgBanks NesTurboAudio::GetPrgBanks(MMC1& mapper)
{
	return { static_cast<uint32_t>(mapper.GetAbsoluteAddress(0x8000).Address),
		static_cast<uint32_t>(mapper.GetAbsoluteAddress(0xC000).Address) };
}

bool NesTurboAudio::IsApuWrite(uint16_t address)
{
	return (address >= 0x4000 && address <= 0x4013) || address == 0x4015 || address == 0x4017;
}

bool NesTurboAudio::IsApuDummyRead(uint16_t address, MemoryOperationType operation)
{
	// Indexed stores may read a write-only APU address before writing it.
	return operation == MemoryOperationType::DummyRead && address >= 0x4000 && address <= 0x4013;
}

bool NesTurboAudio::Verify(NesConsole& console, const NesTurboAudioProfile& profile, const vector<NesTurboAudioFrame>& frames)
{
	if(frames.empty()) {
		return false;
	}
	NesTurboAudio audio(console, profile);
	audio._verifying = true;
	if(!audio.StartAudio(false)) {
		return false;
	}
	uint8_t* ram = audio._audioConsole->GetMemoryManager()->GetInternalRam();
	std::copy_n(frames.front().Ram.begin(), NesTurboAudioFrame::InternalRamSize, ram);
	if(audio._audioMapper && audio._audioMapper->GetAudioWorkRam()) {
		std::copy_n(frames.front().Ram.begin() + NesTurboAudioFrame::InternalRamSize,
			NesTurboAudioFrame::CartRamSize, audio._audioMapper->GetAudioWorkRam());
	}
	for(size_t i = 0; i < frames.size(); i++) {
		const NesTurboAudioFrame& frame = frames[i];
		audio._sourceCpu = frame.Cpu;
		audio._sourceMapperState = frame.Mapper;
		audio._sourceBanks = frame.Banks;
		audio._externalApuWrites = frame.ExternalApuWrites;
		audio._apuWritesBeforeCall = frame.ApuWritesBeforeCall;
		if(!audio.CopyInputs(frame.Ram) || !audio.RunSoundRoutine() || audio._observedWrites != frame.Writes) {
			MessageManager::Log("[Turbo audio] APU replay did not match captured update " + std::to_string(i + 1));
			return false;
		}
	}
	return true;
}

void NesTurboAudio::BeginFrame()
{
	_sourceCallsInFrame = 0;
	Emulator* emu = _console.GetEmulator();
	uint32_t speed = emu->GetSettings()->GetEmulationSpeed();
	if(speed > 100 &&
		_console.GetRegion() == ConsoleRegion::Ntsc &&
		(!_profile.Banked() || !emu->GetCheatManager()->HasCheats<CpuType::Nes>()) &&
		!emu->IsRunAheadFrame() &&
		!emu->GetRewindManager()->IsRewinding() &&
		!emu->GetSoundMixer()->IsRecording() &&
		!emu->GetVideoRenderer()->IsRecording()) {
		_frameSpeed = speed;
	} else {
		Reset();
	}
}

bool NesTurboAudio::StartAudio(bool forPlayback)
{
	NesMemoryManager* memory = _console.GetMemoryManager();
	Emulator* emu = _console.GetEmulator();
	MMC1* mapper = nullptr;
	if(_profile.Banked()) {
		mapper = GetMmc1(_console);
		ConsoleMemoryInfo prg = emu->GetMemory(MemoryType::NesPrgRom);
		if(!mapper || !prg.Memory || (!mapper->GetAudioWorkRam() && !_profile.Inputs.empty() && _profile.Inputs.back() >= 0x6000) ||
			emu->GetCheatManager()->HasCheats<CpuType::Nes>() ||
			SHA1::GetHash(static_cast<uint8_t*>(prg.Memory), prg.Size) != _profile.ProgramHash) {
			return false;
		}
	} else {
		for(size_t i = 0; i < _program.size(); i++) {
			_program[i] = memory->DebugRead(static_cast<uint16_t>(_profile.ProgramStart + i));
		}

		// Verify the loaded program too, since disk save patches and cheats can change it.
		if(SHA1::GetHash(_program.data(), _program.size()) != _profile.ProgramHash) {
			return false;
		}
	}

	if(!_profile.Smb && _console.GetApu()->GetState().Dmc.BytesRemaining != 0) {
		return false;
	}
	_audioConsole.reset(new NesConsole(emu, *this));
	if(mapper) {
		_audioMapper = mapper->CreateAudioMapper(_audioConsole.get());
		_audioMapper->SetAudioState(mapper->GetAudioState());
		if(uint8_t* cartRam = mapper->GetAudioWorkRam()) {
			memcpy(_audioMapper->GetAudioWorkRam(), cartRam, NesTurboAudioFrame::CartRamSize);
		}
	}
	_audioConsole->GetCpu()->Reset(false, ConsoleRegion::Ntsc);
	memcpy(_audioConsole->GetMemoryManager()->GetInternalRam(), memory->GetInternalRam(), NesTurboAudioFrame::InternalRamSize);
	if(!_profile.Smb) {
		// A driver may enable and configure its APU channels before entering its update routine.
		const uint32_t version = emu->GetSettings()->GetVersion();
		Serializer saved(version, true);
		saved.Stream(*_console.GetApu(), "apu", -1);
		saved.Stream(*_console.GetSoundMixer(), "mixer", -1);
		std::stringstream snapshot;
		saved.SaveTo(snapshot, 0);
		Serializer restored(version, false);
		if(!restored.LoadFrom(snapshot)) {
			_audioMapper.reset();
			_audioConsole.reset();
			return false;
		}
		restored.Stream(*_audioConsole->GetApu(), "apu", -1);
		restored.Stream(*_audioConsole->GetSoundMixer(), "mixer", -1);
		_audioConsole->GetMemoryManager()->SetAudioTrace(this);
	}
	if(forPlayback) {
		emu->GetSoundMixer()->StopAudio(true);
	}
	return true;
}

void NesTurboAudio::ObserveSourceInstruction(uint16_t address, uint8_t opcode)
{
	if(_profile.ReplaysCommands()) {
		if(_frameSpeed != 0 && !_invalidProgram) {
			CaptureDriverCall(address);
		}
		return;
	}
	if(_sourceRoutineActive && address == _sourceReturnAddress && _console.GetCpu()->GetState().SP == _sourceCpu.SP) {
		_sourceRoutineActive = false;
	}
	if(opcode == 0x20) {
		CaptureSoundRequests(address);
	}
}

bool NesTurboAudio::IsDriverEntry(uint16_t address) const
{
	if(address == _profile.Entry) {
		return true;
	}
	if(_profile.Driver == NesTurboAudioDriver::MachRider) {
		// APU initialization, the priority-checked song request and effect request.
		return address == 0xEAD5 || address == 0xEAF9 || address == 0xEBAE;
	}
	// Capture the targets of the sound jump table, including far calls through RAM.
	return address == 0xF088 || address == 0xEF59 || address == 0xF055 ||
		address == 0xF05C || address == 0xEED3;
}

bool NesTurboAudio::QueueDriverEvent(const DriverEvent& event)
{
	if(_driverEvents.size() >= 512) {
		Reset();
		_invalidProgram = true;
		return false;
	}
	_driverEvents.push_back(event);
	return true;
}

void NesTurboAudio::CaptureDriverCall(uint16_t address)
{
	const NesCpuState& cpu = _console.GetCpu()->GetState();
	if(_insideDriverCall && cpu.SP > _driverStackPointer) {
		_insideDriverCall = false;
	}
	if(_insideDriverCall || !IsDriverEntry(address)) {
		return;
	}

	DriverEvent event{ address };
	MMC1* mapper = _profile.Banked() ? GetMmc1(_console) : nullptr;
	if(_profile.Banked()) {
		// Every entry is in DQ4's verified sound bank. The lower window is
		// copied from the live mapper, since the command can use tables there.
		uint32_t bankOffset = _profile.EntryOffset - (_profile.Entry & 0x3FFF);
		if(!mapper || mapper->GetAbsoluteAddress(address).Address != static_cast<int32_t>(bankOffset + (address & 0x3FFF))) {
			return;
		}
		event.Mapper = mapper->GetAudioState();
		event.Banks = GetPrgBanks(*mapper);
	}
	if(!_audioConsole && !StartAudio(true)) {
		Reset();
		_invalidProgram = true;
		return;
	}

	event.Cpu = cpu;
	// This hook runs at the target. The replay's synthetic JSR will push its own return address.
	event.Cpu.SP += 2;
	const uint8_t* ram = _console.GetMemoryManager()->GetInternalRam();
	for(size_t i = 0; i < _profile.Inputs.size(); i++) {
		event.Inputs[i] = ram[_profile.Inputs[i]];
	}
	if(QueueDriverEvent(event)) {
		_insideDriverCall = true;
		_driverStackPointer = cpu.SP;
	}
}

void NesTurboAudio::CaptureSoundRequests(uint16_t address)
{
	if(_frameSpeed == 0 || _invalidProgram || address > 0xFFFC ||
		(_profile.CallAddress != 0 && address != _profile.CallAddress)) {
		return;
	}
	NesMemoryManager* memory = _console.GetMemoryManager();
	if(memory->DebugReadWord(address + 1) != _profile.Entry) {
		if(_profile.CallAddress != 0) {
			Reset();
			_invalidProgram = true;
		}
		return;
	}
	MMC1* mapper = nullptr;
	if(_profile.Banked()) {
		mapper = GetMmc1(_console);
		if(!mapper || mapper->GetAbsoluteAddress(_profile.Entry).Address != static_cast<int32_t>(_profile.EntryOffset)) {
			return;
		}
		_sourceBanks = GetPrgBanks(*mapper);
		if(!std::binary_search(_profile.Banks.begin(), _profile.Banks.end(), _sourceBanks)) {
			Reset();
			return;
		}
	}
	if(!_audioConsole && !StartAudio(true)) {
		Reset();
		_invalidProgram = true;
		return;
	}

	uint8_t* ram = memory->GetInternalRam();
	if(!_profile.Smb) {
		if(++_sourceCallsInFrame != 1) {
			Reset();
			_invalidProgram = true;
			return;
		}
		_sourceCpu = _console.GetCpu()->GetState();
		if(mapper) {
			_sourceRoutineActive = true;
			_sourceReturnAddress = address + 3;
			_sourceMapperState = mapper->GetAudioState();
			_apuWritesBeforeCall = _externalApuWrites.size();
		}
		_capturedRequest = true;
		for(uint16_t address : _profile.Inputs) {
			uint8_t value = address < 0x800 ? ram[address] : mapper->GetAudioWorkRam()[address - 0x6000];
			if(value != 0 || !std::binary_search(_profile.Queues.begin(), _profile.Queues.end(), address)) {
				_inputs[NesTurboAudioFrame::InputIndex(address)] = value;
			}
		}
		return;
	}
	_gameMode = ram[ModeAddress];
	if(_gameMode == 0) {
		_requests.fill(0);
		return;
	}
	for(size_t i = 0; i < _requests.size(); i++) {
		uint8_t request = ram[RequestsAddress + i];
		if(i >= Noise) {
			_requests[i] |= request;
		} else if(request != 0) {
			_requests[i] = request;
		}
	}
}

void NesTurboAudio::ObserveSourceWrite(uint16_t address, uint8_t value)
{
	if(_profile.Smb || !_audioConsole || !IsApuWrite(address)) {
		return;
	}
	if(_profile.ReplaysCommands()) {
		if(address == 0x4015 && (value & 0x10)) {
			Reset();
			_invalidProgram = true;
		} else if(!_insideDriverCall) {
			QueueDriverEvent({ address, value });
		}
		return;
	}
	uint8_t stackPointer = _console.GetCpu()->GetState().SP;
	bool outsideRoutine = _profile.Banked() ? !_sourceRoutineActive : _sourceCallsInFrame == 0 || stackPointer >= _sourceCpu.SP;
	if((outsideRoutine && !_profile.Banked()) ||
		(address == 0x4015 && (value & 0x10)) || _externalApuWrites.size() >= 512) {
		Reset();
		_invalidProgram = true;
	} else if(outsideRoutine) {
		_externalApuWrites.push_back((static_cast<uint32_t>(address) << 8) | value);
	}
}

bool NesTurboAudio::CopyInputs(const std::array<uint8_t, NesTurboAudioFrame::RamSize>& ram)
{
	uint8_t* internalRam = _audioConsole->GetMemoryManager()->GetInternalRam();
	uint8_t* cartRam = _audioMapper ? _audioMapper->GetAudioWorkRam() : nullptr;
	for(uint16_t address : _profile.Inputs) {
		uint8_t value = ram[NesTurboAudioFrame::InputIndex(address)];
		if(address < 0x800) {
			internalRam[address] = value;
		} else if(cartRam) {
			cartRam[address - 0x6000] = value;
		} else {
			return false;
		}
	}
	return true;
}

void NesTurboAudio::ApplyExternalApuWrites(size_t start, size_t end)
{
	NesMemoryManager* memory = _audioConsole->GetMemoryManager();
	size_t observedCount = _observedWrites.size();
	for(size_t i = start; i < end; i++) {
		uint32_t write = _externalApuWrites[i];
		memory->Write(static_cast<uint16_t>(write >> 8), static_cast<uint8_t>(write), MemoryOperationType::Write);
	}
	// Verification compares only the writes produced by the isolated routine.
	_observedWrites.resize(observedCount);
}

bool NesTurboAudio::RenderAudioFrame()
{
	uint8_t* ram = _audioConsole->GetMemoryManager()->GetInternalRam();
	if(_profile.Smb) {
		ram[ModeAddress] = _gameMode;
		for(size_t i = Noise; i < _requests.size(); i++) {
			// Both square channels prioritize bit 7 before testing lower bits in order.
			uint8_t request = _requests[i];
			_requests[i] = i != Noise && (request & 0x80) ? 0x80 : request & -request;
		}
		std::copy(_requests.begin(), _requests.end(), ram + RequestsAddress);
		_requests.fill(0);
	} else {
		if(!CopyInputs(_inputs)) {
			return false;
		}
		for(uint16_t address : _profile.Queues) {
			_inputs[NesTurboAudioFrame::InputIndex(address)] = 0;
		}
		_capturedRequest = false;
	}
	if(!RunSoundRoutine()) {
		return false;
	}
	_audioConsole->GetSoundMixer()->PlayBufferedAudio();
	_externalApuWrites.clear();
	_apuWritesBeforeCall = 0;
	return true;
}

bool NesTurboAudio::RunSoundRoutine()
{
	if(_audioMapper) {
		_audioMapper->SetAudioState(_sourceMapperState);
		if(GetPrgBanks(*_audioMapper) != _sourceBanks ||
			_audioMapper->GetAbsoluteAddress(_profile.Entry).Address != static_cast<int32_t>(_profile.EntryOffset)) {
			return false;
		}
		ApplyExternalApuWrites(0, _apuWritesBeforeCall);
	}
	NesCpu* cpu = _audioConsole->GetCpu();
	uint64_t startCycle = cpu->GetCycleCount();
	if(!ExecuteDriverCall(_profile.Entry, _sourceCpu)) {
		return false;
	}
	ApplyExternalApuWrites(_apuWritesBeforeCall, _externalApuWrites.size());
	FinishAudioFrame(static_cast<uint32_t>(cpu->GetCycleCount() - startCycle));
	return true;
}

bool NesTurboAudio::RenderDriverFrame()
{
	NesCpu* cpu = _audioConsole->GetCpu();
	uint64_t startCycle = cpu->GetCycleCount();
	// Several game frames can share an audio frame. Keep each command in order,
	// while advancing the driver's periodic music and sound effects once.
	auto update = std::find_if(_driverEvents.rbegin(), _driverEvents.rend(), [&](const DriverEvent& event) {
		return event.Address == _profile.Entry;
	});
	const DriverEvent* lastUpdate = update == _driverEvents.rend() ? nullptr : &*update;
	for(const DriverEvent& event : _driverEvents) {
		if(event.Address == _profile.Entry && &event != lastUpdate) {
			continue;
		}
		if(IsApuWrite(event.Address)) {
			_audioConsole->GetMemoryManager()->Write(event.Address, event.Value, MemoryOperationType::Write);
			continue;
		}
		if(_audioMapper) {
			_audioMapper->SetAudioState(event.Mapper);
			if(GetPrgBanks(*_audioMapper) != event.Banks) {
				return false;
			}
		}
		uint8_t* ram = _audioConsole->GetMemoryManager()->GetInternalRam();
		for(size_t i = 0; i < _profile.Inputs.size(); i++) {
			ram[_profile.Inputs[i]] = event.Inputs[i];
		}
		if(!ExecuteDriverCall(event.Address, event.Cpu) || cpu->GetCycleCount() - startCycle > 29780) {
			return false;
		}
	}
	_driverEvents.clear();
	FinishAudioFrame(static_cast<uint32_t>(cpu->GetCycleCount() - startCycle));
	_audioConsole->GetSoundMixer()->PlayBufferedAudio();
	return true;
}

bool NesTurboAudio::ExecuteDriverCall(uint16_t entry, const NesCpuState& sourceCpu)
{
	NesCpu* cpu = _audioConsole->GetCpu();
	NesCpuState& state = cpu->GetState();
	_callTarget = entry;
	state.PC = CallStubAddress;
	state.SP = 0xFF;
	if(!_profile.Smb) {
		state.A = sourceCpu.A;
		state.X = sourceCpu.X;
		state.Y = sourceCpu.Y;
		state.PS = sourceCpu.PS | 0x04;
		state.SP = sourceCpu.SP;
	}
	_unsupportedAccess = false;
	_observedWrites.clear();
	uint64_t startCycle = cpu->GetCycleCount();
	constexpr uint32_t soundRoutineCycleLimit = 10000;
	const uint32_t programEnd = _profile.ProgramStart + ProgramSize;
	while(cpu->GetPC() != CallReturnAddress) {
		uint16_t pc = cpu->GetPC();
		if((pc != CallStubAddress && (pc < (_profile.Smb ? _profile.Entry : _profile.ProgramStart) || pc >= programEnd)) ||
			cpu->GetCycleCount() - startCycle >= soundRoutineCycleLimit) {
			return false;
		}
		cpu->Exec();
		if(_unsupportedAccess) {
			return false;
		}
	}
	return true;
}

void NesTurboAudio::FinishAudioFrame(uint32_t usedCycles)
{
	// NTSC averages 29,780.5 CPU cycles per rendered frame.
	uint32_t frameCycles = _longAudioFrame ? 29781 : 29780;
	_longAudioFrame = !_longAudioFrame;
	_audioConsole->GetCpu()->RunIdleCycles(frameCycles - usedCycles);
	_audioConsole->GetApu()->EndFrame();
	if(_verifying) {
		_audioConsole->GetSoundMixer()->DiscardBufferedAudio();
	}
}

void NesTurboAudio::EndFrame()
{
	if(!_audioConsole) {
		return;
	}
	if(_sourceRoutineActive) {
		Reset();
		_invalidProgram = true;
		return;
	}
	// A game frame at 250% covers 0.4 audio frames. Keep the remainder across speed changes.
	_audioFrameProgress += 100.0 / _frameSpeed;
	constexpr double roundingTolerance = 1e-9;
	if(_audioFrameProgress < 1.0 - roundingTolerance) {
		return;
	}

	_audioFrameProgress -= 1.0;
	if(_profile.ReplaysCommands()) {
		if(!RenderDriverFrame()) {
			Reset();
			_invalidProgram = true;
		}
		return;
	}
	if(!_profile.Smb && !_capturedRequest) {
		Reset();
		return;
	}
	if(!RenderAudioFrame()) {
		Reset();
		_invalidProgram = true;
	}
}

void NesTurboAudio::Reset()
{
	if(_audioConsole) {
		_audioMapper.reset();
		_audioConsole.reset();
		_console.GetEmulator()->GetSoundMixer()->StopAudio(true);
	}
	_requests.fill(0);
	_inputs.fill(0);
	_externalApuWrites.clear();
	_apuWritesBeforeCall = 0;
	_driverEvents.clear();
	_insideDriverCall = false;
	_capturedRequest = false;
	_sourceRoutineActive = false;
	_audioFrameProgress = 0.0;
	_frameSpeed = 0;
	_gameMode = 0;
	_invalidProgram = false;
	_longAudioFrame = false;
}

void NesTurboAudio::GetMemoryRanges(MemoryRanges& ranges)
{
	uint16_t programEnd = static_cast<uint16_t>(_profile.ProgramStart + ProgramSize - 1);
	if(_profile.Banked()) {
		ranges.AddHandler(MemoryOperation::Any, 0x6000, programEnd);
	} else {
		ranges.AddHandler(MemoryOperation::Read, _profile.ProgramStart, programEnd);
	}
	ranges.AddHandler(MemoryOperation::Read, CallStubAddress, CallReturnAddress - 1);
}

uint8_t NesTurboAudio::ReadRam(uint16_t address)
{
	if(address >= 0x6000 && _profile.Banked()) {
		return _audioMapper ? _audioMapper->ReadRam(address) : 0;
	}
	if(address >= _profile.ProgramStart) {
		return _program[address - _profile.ProgramStart];
	}
	const uint8_t callStub[] = {
		0x20,
		static_cast<uint8_t>(_callTarget),
		static_cast<uint8_t>(_callTarget >> 8),
	};
	return callStub[address - CallStubAddress];
}

void NesTurboAudio::WriteRam(uint16_t address, uint8_t value)
{
	if(_audioMapper) {
		_audioMapper->WriteRam(address, value);
	}
}

void NesTurboAudio::OnRead(uint16_t address, uint8_t, MemoryOperationType operation)
{
	if(_audioMapper && address >= 0x6000) {
		_unsupportedAccess |= _audioMapper->GetAbsoluteAddress(address).Address < 0;
		return;
	}
	if(address >= 0x2000 && address < _profile.ProgramStart &&
		(address < CallStubAddress || address > CallReturnAddress) && !IsApuDummyRead(address, operation)) {
		_unsupportedAccess = true;
	}
}

void NesTurboAudio::OnWrite(uint16_t address, uint8_t value)
{
	if(address < 0x2000) {
		return;
	}
	if(_audioMapper && address >= 0x6000) {
		_unsupportedAccess |= _audioMapper->GetAbsoluteAddress(address).Address < 0;
		return;
	}
	if(!IsApuWrite(address) || (address == 0x4015 && (value & 0x10))) {
		_unsupportedAccess = true;
		return;
	}
	if(_verifying) {
		_observedWrites.push_back((static_cast<uint32_t>(address) << 8) | value);
	}
}
