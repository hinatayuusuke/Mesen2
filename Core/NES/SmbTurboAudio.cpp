#include "pch.h"
#include "NES/SmbTurboAudio.h"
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

struct SmbTurboAudio::RomProfile
{
	RomFormat Format;
	uint32_t PrgCrc32;
	const char* ImageSha1;
	uint16_t ProgramStart;
	uint16_t SoundCallAddress;
	uint16_t SoundRoutineAddress;
	const char* ProgramSha1;
};

SmbTurboAudio::SmbTurboAudio(NesConsole& console, const RomProfile& profile)
	: _console(console), _profile(profile)
{
}

SmbTurboAudio::~SmbTurboAudio() = default;

unique_ptr<SmbTurboAudio> SmbTurboAudio::Create(NesConsole& console, RomData& romData)
{
	static constexpr RomProfile profiles[] = {
		// Super Mario Bros. (Japan/USA, PRG 0)
		{ RomFormat::iNes, 0x5CF548D3, "EA343F4E445A9050D4B4FBAC2C77D0693B1D0922",
			0x8000, 0x80E4, 0xF2D0, "FEFA1097449A3A11EBF8C6199E905996C5DC8FBD" },
		// Super Mario Bros. (Japan, FDS)
		{ RomFormat::Fds, 0xE0890CF2, "383AD8E3890A95DE9595F0A6087648F51177DA13",
			0x6000, 0x60EA, 0xD2D0, "3634EB60AD0FBC60A07683CDF98CC6A1701B56A0" },
	};

	for(const RomProfile& profile : profiles) {
		if(romData.Info.Format == profile.Format &&
			romData.Info.Hash.PrgCrc32 == profile.PrgCrc32 &&
			SHA1::GetHash(romData.RawData) == profile.ImageSha1) {
			return unique_ptr<SmbTurboAudio>(new SmbTurboAudio(console, profile));
		}
	}
	return nullptr;
}

uint16_t SmbTurboAudio::GetSoundCallAddress() const
{
	return _profile.SoundCallAddress;
}

void SmbTurboAudio::BeginFrame()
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

bool SmbTurboAudio::StartAudio()
{
	NesMemoryManager* memory = _console.GetMemoryManager();
	for(size_t i = 0; i < _program.size(); i++) {
		_program[i] = memory->DebugRead(static_cast<uint16_t>(_profile.ProgramStart + i));
	}

	// Verify the loaded program too, since disk save patches and cheats can change it.
	if(SHA1::GetHash(_program.data(), _program.size()) != _profile.ProgramSha1) {
		return false;
	}

	Emulator* emu = _console.GetEmulator();
	_audioConsole.reset(new NesConsole(emu, *this));
	_audioConsole->GetCpu()->Reset(false, ConsoleRegion::Ntsc);
	memcpy(_audioConsole->GetMemoryManager()->GetInternalRam(), memory->GetInternalRam(), InternalRamSize);
	emu->GetSoundMixer()->StopAudio(true);
	return true;
}

void SmbTurboAudio::CaptureSoundRequests()
{
	if(_frameSpeed == 0 || _invalidProgram) {
		return;
	}
	NesMemoryManager* memory = _console.GetMemoryManager();
	if(memory->DebugReadWord(_profile.SoundCallAddress + 1) != _profile.SoundRoutineAddress ||
		(!_audioConsole && !StartAudio())) {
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

bool SmbTurboAudio::RenderAudioFrame()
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
	const uint32_t programEnd = _profile.ProgramStart + ProgramSize;
	while(cpu->GetPC() != CallReturnAddress) {
		uint16_t pc = cpu->GetPC();
		if((pc != CallStubAddress && (pc < _profile.SoundRoutineAddress || pc >= programEnd)) ||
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

void SmbTurboAudio::EndFrame()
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

void SmbTurboAudio::Reset()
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

void SmbTurboAudio::GetMemoryRanges(MemoryRanges& ranges)
{
	uint16_t programEnd = static_cast<uint16_t>(_profile.ProgramStart + ProgramSize - 1);
	ranges.AddHandler(MemoryOperation::Read, _profile.ProgramStart, programEnd);
	ranges.AddHandler(MemoryOperation::Read, CallStubAddress, CallReturnAddress - 1);
}

uint8_t SmbTurboAudio::ReadRam(uint16_t address)
{
	if(address >= _profile.ProgramStart) {
		return _program[address - _profile.ProgramStart];
	}
	const uint8_t callStub[] = {
		0x20,
		static_cast<uint8_t>(_profile.SoundRoutineAddress),
		static_cast<uint8_t>(_profile.SoundRoutineAddress >> 8),
	};
	return callStub[address - CallStubAddress];
}
