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
		return unique_ptr<NesTurboAudio>(new NesTurboAudio(console, *profile));
	}
	return nullptr;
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
	std::copy(frames.front().Ram.begin(), frames.front().Ram.end(), ram);
	for(size_t i = 0; i < frames.size(); i++) {
		const NesTurboAudioFrame& frame = frames[i];
		for(uint16_t address : profile.Inputs) {
			ram[address] = frame.Ram[address];
		}
		audio._sourceCpu = frame.Cpu;
		if(!audio.RunSoundRoutine() || audio._observedWrites != frame.Writes) {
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
	for(size_t i = 0; i < _program.size(); i++) {
		_program[i] = memory->DebugRead(static_cast<uint16_t>(_profile.ProgramStart + i));
	}

	// Verify the loaded program too, since disk save patches and cheats can change it.
	if(SHA1::GetHash(_program.data(), _program.size()) != _profile.ProgramHash) {
		return false;
	}

	Emulator* emu = _console.GetEmulator();
	if(!_profile.Smb && _console.GetApu()->GetState().Dmc.BytesRemaining != 0) {
		return false;
	}
	_audioConsole.reset(new NesConsole(emu, *this));
	_audioConsole->GetCpu()->Reset(false, ConsoleRegion::Ntsc);
	memcpy(_audioConsole->GetMemoryManager()->GetInternalRam(), memory->GetInternalRam(), InternalRamSize);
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

void NesTurboAudio::CaptureSoundRequests(uint16_t address)
{
	if(_frameSpeed == 0 || _invalidProgram || (_profile.CallAddress != 0 && address != _profile.CallAddress)) {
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
		_capturedRequest = true;
		for(uint16_t address : _profile.Inputs) {
			if(ram[address] != 0 || !std::binary_search(_profile.Queues.begin(), _profile.Queues.end(), address)) {
				_inputs[address] = ram[address];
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
	uint8_t stackPointer = _console.GetCpu()->GetState().SP;
	if(_sourceCallsInFrame == 0 || stackPointer >= _sourceCpu.SP ||
		(address == 0x4015 && (value & 0x10))) {
		Reset();
		_invalidProgram = true;
	}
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
		for(uint16_t address : _profile.Inputs) {
			ram[address] = _inputs[address];
		}
		for(uint16_t address : _profile.Queues) {
			_inputs[address] = 0;
		}
		_capturedRequest = false;
	}
	if(!RunSoundRoutine()) {
		return false;
	}
	_audioConsole->GetSoundMixer()->PlayBufferedAudio();
	return true;
}

bool NesTurboAudio::RunSoundRoutine()
{
	NesCpu* cpu = _audioConsole->GetCpu();
	NesCpuState& state = cpu->GetState();
	state.PC = CallStubAddress;
	state.SP = 0xFF;
	if(!_profile.Smb) {
		state.A = _sourceCpu.A;
		state.X = _sourceCpu.X;
		state.Y = _sourceCpu.Y;
		state.PS = _sourceCpu.PS | 0x04;
		state.SP = _sourceCpu.SP;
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

	// NTSC averages 29,780.5 CPU cycles per rendered frame.
	uint32_t frameCycles = _longAudioFrame ? 29781 : 29780;
	_longAudioFrame = !_longAudioFrame;
	cpu->RunIdleCycles(frameCycles - static_cast<uint32_t>(cpu->GetCycleCount() - startCycle));
	_audioConsole->GetApu()->EndFrame();
	if(_verifying) {
		_audioConsole->GetSoundMixer()->DiscardBufferedAudio();
	}
	return true;
}

void NesTurboAudio::EndFrame()
{
	if(!_audioConsole) {
		return;
	}
	// A game frame at 250% covers 0.4 audio frames. Keep the remainder across speed changes.
	_audioFrameProgress += 100.0 / _frameSpeed;
	constexpr double roundingTolerance = 1e-9;
	if(_audioFrameProgress < 1.0 - roundingTolerance) {
		return;
	}

	_audioFrameProgress -= 1.0;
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
		_audioConsole.reset();
		_console.GetEmulator()->GetSoundMixer()->StopAudio(true);
	}
	_requests.fill(0);
	_inputs.fill(0);
	_capturedRequest = false;
	_audioFrameProgress = 0.0;
	_frameSpeed = 0;
	_gameMode = 0;
	_invalidProgram = false;
	_longAudioFrame = false;
}

void NesTurboAudio::GetMemoryRanges(MemoryRanges& ranges)
{
	uint16_t programEnd = static_cast<uint16_t>(_profile.ProgramStart + ProgramSize - 1);
	ranges.AddHandler(MemoryOperation::Read, _profile.ProgramStart, programEnd);
	ranges.AddHandler(MemoryOperation::Read, CallStubAddress, CallReturnAddress - 1);
}

uint8_t NesTurboAudio::ReadRam(uint16_t address)
{
	if(address >= _profile.ProgramStart) {
		return _program[address - _profile.ProgramStart];
	}
	const uint8_t callStub[] = {
		0x20,
		static_cast<uint8_t>(_profile.Entry),
		static_cast<uint8_t>(_profile.Entry >> 8),
	};
	return callStub[address - CallStubAddress];
}


void NesTurboAudio::OnRead(uint16_t address, uint8_t, MemoryOperationType operation)
{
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
	if(!IsApuWrite(address) || (address == 0x4015 && (value & 0x10))) {
		_unsupportedAccess = true;
		return;
	}
	if(_verifying) {
		_observedWrites.push_back((static_cast<uint32_t>(address) << 8) | value);
	}
}
