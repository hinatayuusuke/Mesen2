#include "pch.h"
#include "NES/Mappers/FDS/SmbFdsTurboAudio.h"
#include "NES/APU/NesApu.h"
#include "NES/NesConsole.h"
#include "NES/NesCpu.h"
#include "NES/NesMemoryManager.h"
#include "NES/NesSoundMixer.h"
#include "NES/RomData.h"
#include "Shared/Audio/SoundMixer.h"
#include "Shared/Emulator.h"
#include "Shared/EmuSettings.h"
#include "Shared/RewindManager.h"
#include "Shared/Video/VideoRenderer.h"
#include "Utilities/sha1.h"

SmbFdsTurboAudio::SmbFdsTurboAudio(NesConsole& console) : _console(console)
{
}

SmbFdsTurboAudio::~SmbFdsTurboAudio() = default;

bool SmbFdsTurboAudio::Supports(RomData& romData)
{
	return romData.Info.Format == RomFormat::Fds &&
		romData.Info.Hash.PrgCrc32 == 0xE0890CF2 &&
		SHA1::GetHash(romData.RawData) == "383AD8E3890A95DE9595F0A6087648F51177DA13";
}

void SmbFdsTurboAudio::BeginFrame()
{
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

bool SmbFdsTurboAudio::StartAudio()
{
	NesMemoryManager* memory = _console.GetMemoryManager();
	for(size_t i = 0; i < _program.size(); i++) {
		_program[i] = memory->DebugRead(static_cast<uint16_t>(ProgramStart + i));
	}

	// Verify the loaded program too, since FDS save data can patch disk contents.
	if(SHA1::GetHash(_program.data(), _program.size()) != "3634EB60AD0FBC60A07683CDF98CC6A1701B56A0") {
		return false;
	}

	Emulator* emu = _console.GetEmulator();
	_audioConsole.reset(new NesConsole(emu, *this));
	_audioConsole->GetCpu()->Reset(false, ConsoleRegion::Ntsc);
	memcpy(_audioConsole->GetMemoryManager()->GetInternalRam(), memory->GetInternalRam(), InternalRamSize);
	emu->GetSoundMixer()->StopAudio(true);
	return true;
}

void SmbFdsTurboAudio::CaptureSoundRequests()
{
	if(_frameSpeed == 0 || _invalidProgram) {
		return;
	}
	NesMemoryManager* memory = _console.GetMemoryManager();
	if(memory->DebugReadWord(SoundCallAddress + 1) != SoundRoutineAddress || (!_audioConsole && !StartAudio())) {
		Reset();
		_invalidProgram = true;
		return;
	}

	uint8_t* ram = memory->GetInternalRam();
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

bool SmbFdsTurboAudio::RenderAudioFrame()
{
	uint8_t* ram = _audioConsole->GetMemoryManager()->GetInternalRam();
	ram[ModeAddress] = _gameMode;
	for(size_t i = Noise; i < _requests.size(); i++) {
		// Both square channels prioritize bit 7 before testing lower bits in order.
		uint8_t request = _requests[i];
		_requests[i] = i != Noise && (request & 0x80) ? 0x80 : request & -request;
	}
	std::copy(_requests.begin(), _requests.end(), ram + RequestsAddress);
	_requests.fill(0);

	NesCpu* cpu = _audioConsole->GetCpu();
	cpu->GetState().PC = CallStubAddress;
	cpu->GetState().SP = 0xFF;
	uint64_t startCycle = cpu->GetCycleCount();
	constexpr uint32_t soundRoutineCycleLimit = 10000;
	while(cpu->GetPC() != CallReturnAddress) {
		uint16_t pc = cpu->GetPC();
		if((pc != CallStubAddress && (pc < SoundRoutineAddress || pc > ProgramEnd)) ||
			cpu->GetCycleCount() - startCycle >= soundRoutineCycleLimit) {
			return false;
		}
		cpu->Exec();
	}

	// NTSC averages 29,780.5 CPU cycles per rendered frame.
	uint32_t frameCycles = _longAudioFrame ? 29781 : 29780;
	_longAudioFrame = !_longAudioFrame;
	cpu->RunIdleCycles(frameCycles - static_cast<uint32_t>(cpu->GetCycleCount() - startCycle));
	_audioConsole->GetApu()->EndFrame();
	_audioConsole->GetSoundMixer()->PlayBufferedAudio();
	return true;
}

void SmbFdsTurboAudio::EndFrame()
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
	if(!RenderAudioFrame()) {
		Reset();
		_invalidProgram = true;
	}
}

void SmbFdsTurboAudio::Reset()
{
	if(_audioConsole) {
		_audioConsole.reset();
		_console.GetEmulator()->GetSoundMixer()->StopAudio(true);
	}
	_requests.fill(0);
	_audioFrameProgress = 0.0;
	_frameSpeed = 0;
	_gameMode = 0;
	_invalidProgram = false;
	_longAudioFrame = false;
}

void SmbFdsTurboAudio::GetMemoryRanges(MemoryRanges& ranges)
{
	ranges.AddHandler(MemoryOperation::Read, ProgramStart, ProgramEnd);
	ranges.AddHandler(MemoryOperation::Read, CallStubAddress, CallReturnAddress - 1);
}

uint8_t SmbFdsTurboAudio::ReadRam(uint16_t address)
{
	if(address >= ProgramStart) {
		return _program[address - ProgramStart];
	}
	constexpr uint8_t callStub[] = { 0x20, SoundRoutineAddress & 0xFF, SoundRoutineAddress >> 8 };
	return callStub[address - CallStubAddress];
}
