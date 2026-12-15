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
		if(profile->Banked() && !GetAudioMapper(console)) {
			return nullptr;
		}
		return unique_ptr<NesTurboAudio>(new NesTurboAudio(console, *profile));
	}
	return nullptr;
}

namespace
{
	// Only mappers admitted by GetAudioMapper reach the replay helpers.
	template<typename F>
	auto WithAudioMapper(BaseMapper& mapper, F fn)
	{
		if(auto* mmc1 = dynamic_cast<MMC1*>(&mapper)) return fn(*mmc1);
		if(auto* mmc3 = dynamic_cast<MMC3*>(&mapper)) return fn(*mmc3);
		if(auto* vrc = dynamic_cast<VRC6*>(&mapper)) return fn(*vrc);
		return fn(dynamic_cast<VRC2_4&>(mapper));
	}
}

NesAudioMapper NesTurboAudio::MapperKind(const BaseMapper* mapper)
{
	if(dynamic_cast<const MMC1*>(mapper)) return NesAudioMapper::Mmc1;
	if(dynamic_cast<const MMC3*>(mapper)) return NesAudioMapper::Mmc3;
	if(auto* vrc = dynamic_cast<const VRC2_4*>(mapper)) return vrc->IsVrc4() ? NesAudioMapper::Vrc4 : NesAudioMapper::Vrc2c;
	if(dynamic_cast<const VRC6*>(mapper)) return NesAudioMapper::Vrc6b;
	return NesAudioMapper::Linear;
}

BaseMapper* NesTurboAudio::GetAudioMapper(NesConsole& console)
{
	auto* mapper = console.GetMapper();
	if(MapperKind(mapper) == NesAudioMapper::Linear) return nullptr;
	return WithAudioMapper(*mapper, [](auto& m) { return m.CanReplayAudio(); }) ? mapper : nullptr;
}

bool NesTurboAudio::Uses8kBanks(const BaseMapper* mapper)
{
	auto kind = MapperKind(mapper);
	return kind == NesAudioMapper::Mmc3 || kind == NesAudioMapper::Vrc2c || kind == NesAudioMapper::Vrc4 || kind == NesAudioMapper::Vrc6b;
}

bool NesTurboAudio::IsAudioRegister(const BaseMapper* mapper, uint16_t address)
{
	switch(MapperKind(mapper)) {
		case NesAudioMapper::Vrc6b: return VRC6::IsAudioRegister(address);
		case NesAudioMapper::Mmc3: return MMC3::IsAudioRegister(address);
		case NesAudioMapper::Vrc2c:
		case NesAudioMapper::Vrc4: return static_cast<const VRC2_4*>(mapper)->IsAudioRegister(address);
		default: return false;
	}
}

bool NesTurboAudio::MapsDmcBank(BaseMapper* mapper, uint32_t offset)
{
	// MADARA switches $C000 during DMA. Only the last 8 KiB is fixed.
	// Other VRC replay requires two
	// fixed pages, independent of swaps in the music data window at $A000.
	if(!mapper) return true;
	auto lo = mapper->GetAbsoluteAddress(0xC000);
	auto hi = mapper->GetAbsoluteAddress(0xE000);
	if(dynamic_cast<VRC6*>(mapper)) {
		return hi.Type == MemoryType::NesPrgRom && hi.Address == int32_t(offset);
	}
	return lo.Type == MemoryType::NesPrgRom && hi.Type == MemoryType::NesPrgRom &&
		lo.Address == int32_t(offset) && hi.Address == int32_t(offset + 0x2000);
}

NesTurboAudioProfile::PrgBanks NesTurboAudio::GetPrgBanks(BaseMapper& mapper)
{
	NesTurboAudioProfile::PrgBanks banks = {};
	unsigned size = Uses8kBanks(&mapper) ? 0x2000 : 0x4000;
	for(unsigned i = 0; i < 0x8000 / size; i++) {
		banks[i] = static_cast<uint32_t>(mapper.GetAbsoluteAddress(0x8000 + i * size).Address);
	}
	return banks;
}

NesTurboAudio::MapperState NesTurboAudio::GetMapperState(BaseMapper& mapper)
{
	return WithAudioMapper(mapper, [](auto& m) -> MapperState { return m.GetAudioState(); });
}

void NesTurboAudio::SetMapperState(BaseMapper& mapper, const MapperState& state)
{
	WithAudioMapper(mapper, [&](auto& m) { m.SetAudioState(std::get<decltype(m.GetAudioState())>(state)); });
}

uint8_t* NesTurboAudio::GetAudioWorkRam(BaseMapper* mapper)
{
	return mapper ? WithAudioMapper(*mapper, [](auto& m) { return m.GetAudioWorkRam(); }) : nullptr;
}

bool NesTurboAudio::CanAccessAudioRam(BaseMapper* mapper, uint16_t address, bool write)
{
	if(auto* vrc = dynamic_cast<VRC6*>(mapper)) return vrc->AudioRamAccessible();
	if(auto* mmc3 = dynamic_cast<MMC3*>(mapper)) {
		return mmc3->AudioRamAccessible(write);
	}
	return mapper && mapper->GetAbsoluteAddress(address).Address >= 0;
}

bool NesTurboAudio::IsApuWrite(uint16_t address)
{
	return (address >= 0x4000 && address <= 0x4013) || address == 0x4015 || address == 0x4017;
}

bool NesTurboAudio::IsApuDummyRead(uint16_t address, MemoryOperationType operation)
{
	// Indexed stores dummy-read a write-only APU address. A DMC halt can
	// repeat that read, e.g. during a pulse update in a VRC2c battle.
	return (operation == MemoryOperationType::DummyRead || operation == MemoryOperationType::DmaRead) &&
		address >= 0x4000 && address <= 0x4013;
}

bool NesTurboAudio::IsDriverRam(uint16_t address, bool banked)
{
	if(address < 0x2000) {
		return (address & 0x700) != 0x100;
	}
	return banked && address >= 0x6000 && address < 0x8000;
}

uint16_t NesTurboAudio::NormalizeRamAddress(uint16_t address)
{
	return address < 0x2000 ? address & 0x7FF : address;
}

void NesTurboAudio::CopyDriverRam(NesConsole& console, BaseMapper* mapper, std::array<uint8_t, NesTurboAudioRam::RamSize>& ram)
{
	std::copy_n(console.GetMemoryManager()->GetInternalRam(), NesTurboAudioRam::InternalRamSize, ram.begin());
	if(auto* cartRam = GetAudioWorkRam(mapper)) {
		std::copy_n(cartRam, NesTurboAudioRam::CartRamSize, ram.begin() + NesTurboAudioRam::InternalRamSize);
	}
}

string NesTurboAudio::SaveAudioState(NesConsole& console)
{
	Serializer saved(console.GetEmulator()->GetSettings()->GetVersion(), true);
	if(console._vrc6Audio) saved.Stream(*console._vrc6Audio, "vrc6", -1);
	saved.Stream(*console.GetApu(), "apu", -1);
	saved.Stream(*console.GetSoundMixer(), "mixer", -1);
	bool dmcIrq = console.GetCpu()->HasIrqSource(IRQSource::DMC);
	saved.Stream(dmcIrq, "dmcIrq");
	console.GetCpu()->SerializeAudioDmc(saved);
	std::stringstream snapshot;
	saved.SaveTo(snapshot, 0);
	return snapshot.str();
}

bool NesTurboAudio::LoadAudioState(const string& snapshot)
{
	Serializer restored(_console.GetEmulator()->GetSettings()->GetVersion(), false);
	std::stringstream stream(snapshot);
	if(!restored.LoadFrom(stream)) {
		return false;
	}
	if(_audioConsole->_vrc6Audio) restored.Stream(*_audioConsole->_vrc6Audio, "vrc6", -1);
	restored.Stream(*_audioConsole->GetApu(), "apu", -1);
	restored.Stream(*_audioConsole->GetSoundMixer(), "mixer", -1);
	if(_profile.Analyzed()) {
		bool dmcIrq = false;
		restored.Stream(dmcIrq, "dmcIrq");
		auto* cpu = _audioConsole->GetCpu();
		if(dmcIrq) {
			cpu->SetIrqSource(IRQSource::DMC);
		} else {
			cpu->ClearIrqSource(IRQSource::DMC);
		}
	}
	if(_profile.HasDmcWindow()) {
		_audioConsole->GetCpu()->SerializeAudioDmc(restored);
	}
	return true;
}

NesTurboAudio::Channels NesTurboAudio::GetChannels(NesConsole& console)
{
	ApuState state = console.GetApu()->GetState();
	auto channel = [](const auto& state, bool audible) {
		return uint16_t(state.Period | (state.Enabled ? 0x8000 : 0) | (audible ? 0x4000 : 0));
	};
	auto envelopeAudible = [](const auto& state) {
		return state.LengthCounter.Counter && (state.Envelope.ConstantVolume ? state.Envelope.Volume : state.Envelope.Counter);
	};
	Channels channels = {
		channel(state.Square1, envelopeAudible(state.Square1)), channel(state.Square2, envelopeAudible(state.Square2)),
		channel(state.Triangle, state.Triangle.LengthCounter.Counter && state.Triangle.LinearCounter),
		channel(state.Noise, envelopeAudible(state.Noise)), state.Dmc.BytesRemaining
	};
	if(console._vrc6Audio) console._vrc6Audio->GetTones(channels[5], channels[6], channels[7]);
	return channels;
}

void NesTurboAudio::BeginFrame()
{
	_sourceCallsInFrame = 0;
	_recoverableFallback = false;
	_dmc.FallingBack = _dmc.Busy = false;
	Emulator* emu = _console.GetEmulator();
	uint32_t speed = emu->GetSettings()->GetEmulationSpeed();
	if(speed > 100 &&
		_console.GetRegion() == ConsoleRegion::Ntsc &&
		((!_profile.Banked() && !_profile.Analyzed()) || !emu->GetCheatManager()->HasCheats<CpuType::Nes>()) &&
		!emu->IsRunAheadFrame() &&
		!emu->GetRewindManager()->IsRewinding() &&
		!emu->GetSoundMixer()->IsRecording() &&
		!emu->GetVideoRenderer()->IsRecording()) {
		if(_invalidProgram) {
			return;
		}
		if(_profile.HasDmcWindow()) {
			if(_profile.IsVrc6()) {
				auto dmc = _console.GetApu()->GetState().Dmc;
				if(dmc.Loop || dmc.IrqEnabled || (dmc.BytesRemaining &&
					(dmc.NextSampleAddr < 0xE000 || dmc.NextSampleAddr + dmc.BytesRemaining > 0x10000))) {
					FallBackForFrame(false);
					return;
				}
			}
			_frameSpeed = speed;
			return;
		}
		bool dmcPlaying = !_profile.Smb && _console.GetApu()->IsDmcSamplePlaying();
		if(_profile.Analyzed()) {
			if(dmcPlaying) {
				DeferForDmc();
				return;
			}
			if(_dmc.QuietFramesRemaining) {
				_dmc.FallingBack = true;
				return;
			}
		}
		if(!dmcPlaying) {
			_frameSpeed = speed;
			return;
		}
	}
	Reset();
}

void NesTurboAudio::DeferForDmc()
{
	uint32_t frame = _console.GetEmulator()->GetFrameCount();
	if(_frameSpeed) {
		// Use a longer quiet period if a new request arrives shortly after an earlier fallback.
		uint32_t lastBusyFrame = _dmc.LastBusyFrame;
		Reset();
		if(lastBusyFrame && frame - lastBusyFrame <= RepeatedDmcQuietFrames) {
			_dmc.QuietFramesRequired = RepeatedDmcQuietFrames;
		}
	}
	_dmc.LastBusyFrame = frame;
	_dmc.FallingBack = _dmc.Busy = true;
	_dmc.QuietFramesRemaining = _dmc.QuietFramesRequired;
}

void NesTurboAudio::FallBackForFrame(bool requestEvidence)
{
	Reset(!_profile.Uses8kBanks());
	_recoverableFallback = requestEvidence;
	_resumeAfterFallback = _profile.Uses8kBanks();
}

bool NesTurboAudio::StartAudio(bool forPlayback)
{
	NesMemoryManager* memory = _console.GetMemoryManager();
	Emulator* emu = _console.GetEmulator();
	BaseMapper* mapper = nullptr;
	if(_profile.Banked()) {
		mapper = GetAudioMapper(_console);
		ConsoleMemoryInfo prg = emu->GetMemory(MemoryType::NesPrgRom);
		if(!mapper || Uses8kBanks(mapper) != _profile.Uses8kBanks() ||
			(_profile.Uses8kBanks() && MapperKind(mapper) != _profile.Mapper) || !prg.Memory ||
			(!GetAudioWorkRam(mapper) && ((!_profile.Inputs.empty() && _profile.Inputs.back() >= 0x6000) ||
				(!_profile.SharedRam.empty() && _profile.SharedRam.back() >= 0x6000))) ||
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

	if(forPlayback && !_profile.Smb && !_profile.HasDmcWindow() && _console.GetApu()->GetState().Dmc.BytesRemaining != 0) {
		return false;
	}
	const auto dmc = _console.GetApu()->GetState().Dmc;
	// VRC4 can enter with a switched $C000 page even when the driver
	// never plays samples. Check the fixed window at each DMA read.
	const bool needsWindow = _profile.Mapper != NesAudioMapper::Vrc4 || dmc.BytesRemaining != 0;
	if(forPlayback && _profile.HasDmcWindow() && (dmc.IrqEnabled || dmc.Loop ||
		(needsWindow && !MapsDmcBank(mapper, _profile.DmcWindowStart())))) {
		return false;
	}
	_audioConsole.reset(new NesConsole(emu, *this));
	if(mapper) {
		_audioMapper = WithAudioMapper(*mapper, [&](auto& m) -> unique_ptr<BaseMapper> {
			return m.CreateAudioMapper(_audioConsole.get());
		});
		if(auto* vrc = dynamic_cast<VRC6*>(_audioMapper.get())) _audioConsole->_vrc6Audio = vrc->Audio();
		SetMapperState(*_audioMapper, GetMapperState(*mapper));
		if(uint8_t* cartRam = GetAudioWorkRam(mapper)) {
			memcpy(GetAudioWorkRam(_audioMapper.get()), cartRam, NesTurboAudioRam::CartRamSize);
		}
	}
	_audioConsole->GetCpu()->Reset(false, ConsoleRegion::Ntsc);
	memcpy(_audioConsole->GetMemoryManager()->GetInternalRam(), memory->GetInternalRam(), NesTurboAudioRam::InternalRamSize);
	if(!_profile.Smb) {
		// A driver may enable and configure its APU channels before entering its update routine.
		if(_profile.Analyzed()) {
			_audioConsole->GetCpu()->GetState().CycleCount = _console.GetMasterClock();
		}
		if(!LoadAudioState(SaveAudioState(_console))) {
			_audioMapper.reset();
			_audioConsole.reset();
			return false;
		}
		_audioConsole->GetMemoryManager()->SetAudioTrace(this);
	}
	if(forPlayback && !_profile.Analyzed()) {
		emu->GetSoundMixer()->StopAudio(true);
		_audioStarted = true;
	}
	return true;
}

NesTurboAudio::VideoIrq::Step NesTurboAudio::VideoIrq::Observe(NesConsole& console, const string& hash, uint16_t pc, uint8_t opcode)
{
	if(!Active) {
		if(pc != 0xEACC || hash != MadaraPrg) return Step::Outside;
		Entry = console.GetCpu()->GetState();
		if(Entry.SP < 5 || Entry.SP > 0xFC) return Step::Unsafe;
		Resume = console.GetMemoryManager()->DebugReadWord(0x102 + Entry.SP);
		if(Resume < 0x8000) return Step::Unsafe;
		Active = true;
		Returning = false;
	}
	const auto& cpu = console.GetCpu()->GetState();
	if(Returning) {
		Active = false;
		return pc == Resume && cpu.SP == Entry.SP + 3 && cpu.A == Entry.A && cpu.X == Entry.X &&
			cpu.Y == Entry.Y ? Step::Returned : Step::Unsafe;
	}
	// The fixed PRG hash pins the instructions, but the dispatch can
	// still take other branches. Admit only the two traced video paths.
	if(cpu.CycleCount - Entry.CycleCount > 512 ||
		!((pc >= 0xEACC && pc <= 0xEAF8) || (pc >= 0xE317 && pc <= 0xE33F) || (pc >= 0xE959 && pc <= 0xE95E))) {
		Active = false;
		return Step::Unsafe;
	}
	Returning = pc == 0xE95E && opcode == 0x40;
	return Step::Inside;
}

bool NesTurboAudio::VideoIrq::AllowsWrite(uint16_t address) const
{
	// Stack saves, split counter, CHR pages and IRQ acknowledge only.
	return (address >= 0x100 && address < 0x200) || address == 0x0471 ||
		(address >= 0xD000 && address <= 0xD003) || (address >= 0xE000 && address <= 0xE003) || address == 0xF001;
}

void NesTurboAudio::ObserveSourceInstruction(uint16_t address, uint8_t opcode)
{
	if(_profile.ReplaysCommands()) {
		if(_frameSpeed != 0 && !_invalidProgram) {
			if(_profile.IsVrc6() && _insideDriverCall) {
				auto step = _videoIrq.Observe(_console, _profile.ProgramHash, address, opcode);
				if(step == VideoIrq::Step::Inside) return;
				if(step == VideoIrq::Step::Unsafe) {
					FallBackForFrame(false);
					return;
				}
			}
			if(_profile.Uses8kBanks() && _insideDriverCall && opcode == 0x40 &&
				_console.GetCpu()->GetState().SP <= _driverStackPointer) {
				// The isolated CPU cannot reproduce an interrupt inside this call.
				// A later call can still start from an uninterrupted live state.
				FallBackForFrame(false);
				return;
			}
			_sourceInstruction = address;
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
	if(_profile.Analyzed()) {
		if(address < 0x8000) {
			return false;
		}
		auto command = std::lower_bound(_profile.Commands.begin(), _profile.Commands.end(), NesTurboAudioProfile::Routine{ address, 0 });
		bool blockStart = _profile.OutputBlock && address == _profile.OutputBlock->Start.first;
		if(!_profile.IsUpdateAddress(address) && !blockStart && (command == _profile.Commands.end() || command->first != address)) {
			return false;
		}
		int32_t offset = _console.GetMapper()->GetAbsoluteAddress(address).Address;
		NesTurboAudioProfile::Routine routine{ address, static_cast<uint32_t>(offset) };
		return offset >= 0 && (_profile.IsUpdate(routine) ||
			(blockStart && routine == _profile.OutputBlock->Start) ||
			std::binary_search(_profile.Commands.begin(), _profile.Commands.end(), routine));
	}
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
	if(IsDriverRam(event.Address, _profile.Banked())) {
		for(auto it = _driverEvents.rbegin(); it != _driverEvents.rend() && IsDriverRam(it->Address, _profile.Banked()); ++it) {
			if(it->Address == event.Address) {
				it->Value = event.Value;
				return true;
			}
		}
	}
	if(_driverEvents.size() >= 512) {
		FallBackForFrame(_profile.Uses8kBanks());
		_invalidProgram = !_profile.Uses8kBanks();
		return false;
	}
	_driverEvents.push_back(event);
	return true;
}

void NesTurboAudio::CaptureDriverCall(uint16_t address)
{
	const NesCpuState& cpu = _console.GetCpu()->GetState();
	if(_insideDriverCall && _sourceBlockStop.first) {
		if(cpu.SP > _driverStackPointer || cpu.CycleCount - _sourceBlockStartCycle > (_profile.IsVrc6() ? Vrc6RoutineCycles : MaxRoutineCycles) ||
			(address == _sourceBlockStop.first && cpu.SP == _driverStackPointer &&
				_console.GetMapper()->GetAbsoluteAddress(address).Address != static_cast<int32_t>(_sourceBlockStop.second))) {
			Reset();
			_invalidProgram = true;
			return;
		}
		if(address == _sourceBlockStop.first && cpu.SP == _driverStackPointer) {
			_insideDriverCall = false;
			_sourceBlockStop = {};
		}
	} else if(_insideDriverCall && cpu.SP > _driverStackPointer) {
		_insideDriverCall = false;
	}
	if(_insideDriverCall && _profile.IsVrc6() && cpu.CycleCount - _sourceBlockStartCycle > Vrc6RoutineCycles) {
		FallBackForFrame(false);
		return;
	}
	if(_insideDriverCall || (_profile.Analyzed() && cpu.SP > 0xFD) || !IsDriverEntry(address)) {
		return;
	}

	DriverEvent event{ address };
	event.Periodic = _profile.IsUpdateAddress(address) && (!_profile.Analyzed() ||
		_profile.IsUpdate({ address, static_cast<uint32_t>(_console.GetMapper()->GetAbsoluteAddress(address).Address) }));
	if(_profile.OutputBlock && address == _profile.OutputBlock->Start.first &&
		_console.GetMapper()->GetAbsoluteAddress(address).Address == static_cast<int32_t>(_profile.OutputBlock->Start.second)) {
		event.Stop = _profile.OutputBlock->End;
		event.Periodic = true;
	}
	BaseMapper* mapper = _profile.Banked() ? GetAudioMapper(_console) : nullptr;
	if(_profile.Banked()) {
		// Every entry is in DQ4's verified sound bank. The lower window is
		// copied from the live mapper, since the command can use tables there.
		uint32_t bankOffset = _profile.EntryOffset - (_profile.Entry & 0x3FFF);
		if(!mapper || (!_profile.Analyzed() &&
			mapper->GetAbsoluteAddress(address).Address != static_cast<int32_t>(bankOffset + (address & 0x3FFF)))) {
			return;
		}
		event.Mapper = GetMapperState(*mapper);
		event.Banks = GetPrgBanks(*mapper);
		// VRC drivers frequently switch data pages independently of code.
		// IsDriverEntry checks the physical code address. Let a newly selected
		// data page follow it, then verify the full mapping on the isolated CPU.
		if(_profile.Analyzed() && !_profile.IsVrc() &&
			!std::binary_search(_profile.Banks.begin(), _profile.Banks.end(), event.Banks)) {
			FallBackForFrame(_profile.Uses8kBanks());
			return;
		}
	}
	if(!_audioConsole && !StartAudio(true)) {
		Reset();
		_invalidProgram = true;
		return;
	}

	event.Cpu = cpu;
	// The synthetic JSR adds a return address only for subroutine entries.
	if(!event.Stop.first) {
		event.Cpu.SP += 2;
	}
	const uint8_t* ram = _console.GetMemoryManager()->GetInternalRam();
	const uint8_t* cart = GetAudioWorkRam(mapper);
	for(uint16_t input : _profile.Inputs) {
		if(input >= 0x6000 && !cart) {
			Reset();
			_invalidProgram = true;
			return;
		}
		event.Inputs.push_back(input < 0x800 ? ram[input] : cart[input - 0x6000]);
	}
	if(QueueDriverEvent(event)) {
		_insideDriverCall = true;
		_driverStackPointer = cpu.SP;
		_sourceBlockStop = event.Stop;
		if(event.Stop.first || _profile.IsVrc6()) {
			_sourceBlockStartCycle = cpu.CycleCount;
		}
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
	BaseMapper* mapper = nullptr;
	if(_profile.Banked()) {
		mapper = GetAudioMapper(_console);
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
			_sourceMapperState = GetMapperState(*mapper);
			_apuWritesBeforeCall = _externalApuWrites.size();
		}
		_capturedRequest = true;
		for(uint16_t address : _profile.Inputs) {
			uint8_t value = address < 0x800 ? ram[address] : GetAudioWorkRam(mapper)[address - 0x6000];
			if(value != 0 || !std::binary_search(_profile.Queues.begin(), _profile.Queues.end(), address)) {
				_inputs[NesTurboAudioRam::InputIndex(address)] = value;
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
	if(_videoIrq.Active) {
		if(!_videoIrq.AllowsWrite(address)) FallBackForFrame(false);
		return;
	}
	if(_profile.IsVrc6() && _frameSpeed && address == 0x4015 && (value & 0x10)) {
		auto dmc = _console.GetApu()->GetState().Dmc;
		if(dmc.SampleAddr < 0xE000 || dmc.SampleAddr + dmc.SampleLength > 0x10000) {
			FallBackForFrame(false);
			return;
		}
	}
	if(_profile.IsVrc6() && _frameSpeed && address == 0x4010 && (value & 0xC0)) {
		FallBackForFrame(false);
		return;
	}
	if(_profile.Smb || _invalidProgram) {
		return;
	}
	if(!_profile.HasDmcWindow() && address == 0x4015 && (value & 0x10) && (_frameSpeed || _dmc.FallingBack)) {
		if(_profile.Analyzed()) {
			DeferForDmc();
		} else {
			Reset();
		}
		return;
	}
	if(_frameSpeed == 0 || !_audioConsole) {
		return;
	}
	if(_profile.Analyzed() && !_insideDriverCall && IsDriverRam(address, _profile.Banked())) {
		if(address >= 0x6000 && !CanAccessAudioRam(_console.GetMapper(), address, true)) {
			return;
		}
		address = NormalizeRamAddress(address);
		// An intro-only recording can lack later requests (e.g. FFIII's name
		// entry sound). Forward an external write if the running driver polled
		// that byte before writing it. Leave per-call inputs to CaptureDriverCall.
		bool polled = _profile.Uses8kBanks() && address >= 0x6000 && _polledCartRam[address - 0x6000] &&
			!std::binary_search(_profile.Inputs.begin(), _profile.Inputs.end(), address);
		// A delayed request may store its countdown and command in
		// separate arrays. Only the countdown is read before it expires.
		// Forward external writes to the driver's observed data pages,
		// preserving the isolated CPU's own countdown at normal speed.
		bool driverPage = address < 0x800 && _driverRamPages[address >> 8];
		if(polled || driverPage || std::binary_search(_profile.SharedRam.begin(), _profile.SharedRam.end(), address)) {
			QueueDriverEvent({ address, value });
		}
		return;
	}
	if(!IsSoundWrite(address, _profile.IsVrc6())) {
		return;
	}
	if(_profile.ReplaysCommands()) {
		if(!_insideDriverCall) {
			if(_profile.Analyzed() && (_sourceInstruction < 0x8000 ||
				!std::binary_search(_profile.DirectWrites.begin(), _profile.DirectWrites.end(),
					NesTurboAudioProfile::Routine{ address, static_cast<uint32_t>(_console.GetMapper()->GetAbsoluteAddress(_sourceInstruction).Address) }))) {
				FallBackForFrame(_profile.Uses8kBanks());
				// With DMC replay enabled, request new evidence before resuming.
				// Retrying the same unsupported write every frame clears the device.
				_invalidProgram = _profile.DmcPrgBank.has_value() && !_profile.Uses8kBanks();
			} else {
				QueueDriverEvent({ address, value });
			}
		}
		return;
	}
	uint8_t stackPointer = _console.GetCpu()->GetState().SP;
	bool outsideRoutine = _profile.Banked() ? !_sourceRoutineActive : _sourceCallsInFrame == 0 || stackPointer >= _sourceCpu.SP;
	if((outsideRoutine && !_profile.Banked()) || _externalApuWrites.size() >= 512) {
		Reset();
		_invalidProgram = true;
	} else if(outsideRoutine) {
		_externalApuWrites.push_back((static_cast<uint32_t>(address) << 8) | value);
	}
}

bool NesTurboAudio::CopyInputs(const std::array<uint8_t, NesTurboAudioRam::RamSize>& ram)
{
	uint8_t* internalRam = _audioConsole->GetMemoryManager()->GetInternalRam();
	uint8_t* cartRam = GetAudioWorkRam(_audioMapper.get());
	for(uint16_t address : _profile.Inputs) {
		uint8_t value = ram[NesTurboAudioRam::InputIndex(address)];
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
	for(size_t i = start; i < end; i++) {
		uint32_t write = _externalApuWrites[i];
		memory->Write(static_cast<uint16_t>(write >> 8), static_cast<uint8_t>(write), MemoryOperationType::Write);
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
		if(!CopyInputs(_inputs)) {
			return false;
		}
		for(uint16_t address : _profile.Queues) {
			_inputs[NesTurboAudioRam::InputIndex(address)] = 0;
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
		SetMapperState(*_audioMapper, _sourceMapperState);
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

bool NesTurboAudio::RenderDriverFrame(bool playAudio)
{
	const bool bankedPlayback = _profile.Uses8kBanks() && playAudio;
	const bool repeatUpdate = bankedPlayback && _driverEvents.empty() && _lastPeriodicUpdate &&
		_regularDriverFrames >= MinRegularDriverFrames && _repeatedDriverFrames < MaxRepeatedDriverFrames;
	if(repeatUpdate) {
		// A short gap in the game's calls can straddle several video frames.
		// Reuse only a steady context without game-fed inputs or an output block.
		_driverEvents.push_back(*_lastPeriodicUpdate);
		++_repeatedDriverFrames;
	}
	NesCpu* cpu = _audioConsole->GetCpu();
	uint64_t startCycle = cpu->GetCycleCount();
	// Several game frames can share an audio frame. Keep each command in order,
	// while advancing the driver's periodic music and sound effects once.
	auto update = std::find_if(_driverEvents.rbegin(), _driverEvents.rend(), [](const DriverEvent& event) {
		return event.Periodic && !event.Stop.first;
	});
	const DriverEvent* lastUpdate = update == _driverEvents.rend() ? nullptr : &*update;
	if(_profile.AlternateUpdate && lastUpdate) {
		// At even speeds always taking the last call would skip one phase forever.
		for(const auto& event : _driverEvents) {
			if(event.Periodic && event.Address != _previousUpdateAddress) {
				lastUpdate = &event;
				break;
			}
		}
		_previousUpdateAddress = lastUpdate->Address;
	}
	if(bankedPlayback && !lastUpdate) {
		FallBackForFrame(false);
		return true;
	}
	const DriverEvent* lastOutput = nullptr;
	if(_profile.OutputBlock) {
		// Use the output block before the chosen update. It consumes the
		// previous audio frame's buffer before the update prepares the next.
		auto output = std::find_if(update == _driverEvents.rend() ? _driverEvents.rbegin() : std::next(update),
			_driverEvents.rend(), [](const DriverEvent& event) { return event.Stop.first != 0; });
		lastOutput = output == _driverEvents.rend() ? nullptr : &*output;
	}
	for(const DriverEvent& event : _driverEvents) {
		if(event.Periodic && &event != lastUpdate && &event != lastOutput) {
			continue;
		}
		uint32_t remaining = 29780 - static_cast<uint32_t>(cpu->GetCycleCount() - startCycle);
		// At a scene change the driver can consume several queued effects in
		// one render, including DMA stalls. Keep it within the audio frame.
		uint32_t budget = _profile.IsVrc6() ? std::min(remaining, Vrc6RoutineCycles) :
			_profile.HasDmcWindow() ? remaining : MaxRoutineCycles;
		if(!ExecuteDriverEvent(event, budget) || _unsupportedAccess || cpu->GetCycleCount() - startCycle > 29780) {
			return false;
		}
	}
	if(bankedPlayback && !repeatUpdate) {
		_repeatedDriverFrames = 0;
		if(!_profile.OutputBlock && _profile.Inputs.empty() &&
			std::all_of(_driverEvents.begin(), _driverEvents.end(), [](const DriverEvent& event) { return event.Periodic; })) {
			bool sameMapping = _lastPeriodicUpdate && _lastPeriodicUpdate->Banks == lastUpdate->Banks;
			_regularDriverFrames = sameMapping ? std::min<uint8_t>(MinRegularDriverFrames, _regularDriverFrames + 1) : 1;
			_lastPeriodicUpdate = *lastUpdate;
		} else {
			_regularDriverFrames = 0;
			_lastPeriodicUpdate.reset();
		}
	}
	_driverEvents.clear();
	FinishAudioFrame(static_cast<uint32_t>(cpu->GetCycleCount() - startCycle));
	if(_unsupportedAccess) {
		return false;
	}
	if(!playAudio) {
		_audioConsole->GetSoundMixer()->DiscardBufferedAudio();
		return true;
	}
	if(bankedPlayback) {
		const bool lostSound = _console.GetSoundMixer()->HasAudibleSamples() && !_audioConsole->GetSoundMixer()->HasAudibleSamples();
		_silentDriverFrames = lostSound ? _silentDriverFrames + 1 : 0;
		// At different tempos a musical rest need not line up with the game's
		// audio. Keep the isolated CPU and its song position through short rests.
		// A delayed command can count down on only one of two alternating
		// updates. Allow the same number of ticks before declaring it lost.
		unsigned timeout = _profile.AlternateUpdate ? 2 * SilenceTimeoutFrames : SilenceTimeoutFrames;
		if(_silentDriverFrames >= timeout) {
			// A partial profile can miss a song request while remaining executable.
			// Use the live buffer and take a fresh snapshot at the next entry.
			FallBackForFrame(true);
			return true;
		}
	}
	if(!_audioStarted) {
		// Keep queued audio when switching back from a transient native frame.
		if(!_resumeAfterFallback) {
			_console.GetEmulator()->GetSoundMixer()->StopAudio(true);
		}
		_resumeAfterFallback = false;
		_audioStarted = true;
	}
	_audioConsole->GetSoundMixer()->PlayBufferedAudio();
	return true;
}

bool NesTurboAudio::ExecuteDriverEvent(const DriverEvent& event, uint32_t cycleBudget)
{
	if(IsSoundWrite(event.Address, _profile.IsVrc6())) {
		_audioConsole->GetMemoryManager()->Write(event.Address, event.Value, MemoryOperationType::Write);
		return true;
	}
	uint8_t* ram = _audioConsole->GetMemoryManager()->GetInternalRam();
	uint8_t* cart = GetAudioWorkRam(_audioMapper.get());
	if(IsDriverRam(event.Address, _profile.Banked())) {
		if(event.Address < 0x800) {
			ram[event.Address] = event.Value;
		} else if(cart) {
			cart[event.Address - 0x6000] = event.Value;
		} else {
			return false;
		}
		return true;
	}
	if(_audioMapper) {
		SetMapperState(*_audioMapper, event.Mapper);
		if(GetPrgBanks(*_audioMapper) != event.Banks) {
			return false;
		}
	}
	for(size_t i = 0; i < _profile.Inputs.size(); i++) {
		uint16_t address = _profile.Inputs[i];
		if(address < 0x800) {
			ram[address] = event.Inputs[i];
		} else if(cart) {
			cart[address - 0x6000] = event.Inputs[i];
		} else {
			return false;
		}
	}
	return ExecuteDriverCall(event.Address, event.Cpu, event.Stop, cycleBudget);
}

bool NesTurboAudio::ExecuteDriverCall(uint16_t entry, const NesCpuState& sourceCpu, NesTurboAudioProfile::Routine stop,
	uint32_t cycleBudget)
{
	NesCpu* cpu = _audioConsole->GetCpu();
	NesCpuState& state = cpu->GetState();
	_callTarget = entry;
	if(_profile.Uses8kBanks()) {
		_writtenCartRam.reset();
	}
	state.PC = stop.first ? entry : CallStubAddress;
	state.SP = 0xFF;
	if(!_profile.Smb) {
		state.A = sourceCpu.A;
		state.X = sourceCpu.X;
		state.Y = sourceCpu.Y;
		state.PS = sourceCpu.PS | 0x04;
		state.SP = sourceCpu.SP;
	}
	_unsupportedAccess = false;
	uint64_t startCycle = cpu->GetCycleCount();
	const uint32_t programEnd = _profile.ProgramStart + ProgramSize;
	const uint16_t returnAddress = stop.first ? stop.first : CallReturnAddress;
	size_t delay = 0;
	while(cpu->GetPC() != returnAddress || (stop.first && state.SP != sourceCpu.SP)) {
		uint16_t pc = cpu->GetPC();
		if((pc != CallStubAddress || stop.first) && (pc < (_profile.Smb ? _profile.Entry : _profile.ProgramStart) || pc >= programEnd)) {
			return false;
		}
		if(delay < _verificationDelays.size()) {
			const auto& irq = _verificationDelays[delay];
			int difference = int(cpu->GetCycleCount() - _verificationStart) - irq.Cycle;
			if(difference > 7) return false;
			if(pc == irq.Resume && difference >= -7) {
				RunAudioIdle(irq.Duration);
				++delay;
			}
		}
		if(cpu->GetCycleCount() - startCycle >= cycleBudget) {
			return false;
		}
		cpu->Exec();
		if(_unsupportedAccess) {
			return false;
		}
	}
	if(delay != _verificationDelays.size() || (_profile.IsVrc6() && cpu->GetCycleCount() - startCycle > cycleBudget)) return false;
	return !stop.first || !_audioMapper ||
		_audioMapper->GetAbsoluteAddress(stop.first).Address == static_cast<int32_t>(stop.second);
}

void NesTurboAudio::FinishAudioFrame(uint32_t usedCycles)
{
	// NTSC averages 29,780.5 CPU cycles per rendered frame.
	uint32_t frameCycles = _longAudioFrame ? 29781 : 29780;
	_longAudioFrame = !_longAudioFrame;
	RunAudioIdle(frameCycles - usedCycles);
	_audioConsole->GetApu()->EndFrame();
}

void NesTurboAudio::RunAudioIdle(uint32_t cycles)
{
	auto* cpu = _audioConsole->GetCpu();
	if(_profile.HasDmcWindow()) {
		cpu->RunAudioIdleCycles(cycles);
	} else {
		cpu->RunIdleCycles(cycles);
	}
}

void NesTurboAudio::EndFrame()
{
	if(_dmc.FallingBack) {
		// Only complete game frames without a sample or a new request count toward resuming.
		if(!_dmc.Busy && !_console.GetApu()->IsDmcSamplePlaying()) {
			--_dmc.QuietFramesRemaining;
		}
		return;
	}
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
			// A combination of requests can exceed the isolated frame budget
			// even when each routine was verified at its original timing.
			FallBackForFrame(_profile.Uses8kBanks());
			_invalidProgram = !_profile.Uses8kBanks();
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

void NesTurboAudio::Reset(bool clearAudio)
{
	if(_audioConsole) {
		_audioMapper.reset();
		_audioConsole.reset();
	}
	if(_audioStarted && clearAudio) {
		_console.GetEmulator()->GetSoundMixer()->StopAudio(true);
	}
	_audioStarted = false;
	_requests.fill(0);
	_inputs.fill(0);
	_externalApuWrites.clear();
	_apuWritesBeforeCall = 0;
	_driverEvents.clear();
	_previousUpdateAddress = 0;
	_lastPeriodicUpdate.reset();
	_regularDriverFrames = _repeatedDriverFrames = _silentDriverFrames = 0;
	_driverRamPages.reset();
	_polledCartRam.reset();
	_writtenCartRam.reset();
	_insideDriverCall = false;
	_videoIrq = {};
	_sourceBlockStop = {};
	_capturedRequest = false;
	_sourceRoutineActive = false;
	_audioFrameProgress = 0.0;
	_frameSpeed = 0;
	_gameMode = 0;
	_invalidProgram = false;
	_recoverableFallback = false;
	_resumeAfterFallback = false;
	_longAudioFrame = false;
	_dmc = {};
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
	if(_audioMapper && (!_profile.Uses8kBanks() || address < 0x8000 || IsAudioRegister(_audioMapper.get(), address))) {
		_audioMapper->WriteRam(address, value);
	}
}

void NesTurboAudio::OnRead(uint16_t address, uint8_t value, MemoryOperationType operation)
{
	if(_profile.AlternateUpdate && address < 0x2000 && operation == MemoryOperationType::Read) {
		unsigned page = (address & 0x7FF) >> 8;
		if(page >= 2) _driverRamPages.set(page); // Exclude zero page and stack.
	}
	if(_profile.Analyzed() && address == 0x4015) {
		if(_timedApuAccesses && operation != MemoryOperationType::DmaRead) {
			_timedApuAccesses->push_back({ static_cast<uint16_t>(_audioConsole->GetMasterClock() - _verificationStart), address, value, true });
		}
		return;
	}
	if(_audioMapper && address >= 0x6000) {
		if(_profile.Uses8kBanks() && address < 0x8000 && operation == MemoryOperationType::Read &&
			!_writtenCartRam[address - 0x6000]) {
			_polledCartRam.set(address - 0x6000);
		}
		_unsupportedAccess |= address < 0x8000 ? !CanAccessAudioRam(_audioMapper.get(), address, false) :
			_audioMapper->GetAbsoluteAddress(address).Address < 0;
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
		if(_profile.Uses8kBanks()) {
			if(address < 0x8000) {
				_writtenCartRam.set(address - 0x6000);
			}
			_unsupportedAccess |= address >= 0x8000 && !IsAudioRegister(_audioMapper.get(), address);
			if(_timedApuAccesses && address >= 0x8000 && IsAudioRegister(_audioMapper.get(), address)) {
				_timedApuAccesses->push_back({ static_cast<uint16_t>(_audioConsole->GetMasterClock() - _verificationStart), address, value });
			}
		} else {
			_unsupportedAccess |= _audioMapper->GetAbsoluteAddress(address).Address < 0;
		}
		return;
	}
	if(!IsApuWrite(address) || (!_profile.HasDmcWindow() && address == 0x4015 && (value & 0x10)) ||
		(_profile.HasDmcWindow() && address == 0x4010 && (value & 0xC0))) {
		_unsupportedAccess = true;
		return;
	}
	if(_timedApuAccesses) {
		_timedApuAccesses->push_back({ static_cast<uint16_t>(_audioConsole->GetMasterClock() - _verificationStart), address, value });
	}
}

void NesTurboAudio::OnDmcRead(uint16_t address, uint8_t value)
{
	if(!_profile.HasDmcWindow()) {
		return;
	}
	if(address < (_profile.IsVrc6() ? 0xE000 : 0xC000) || !MapsDmcBank(_audioMapper.get(), _profile.DmcWindowStart())) {
		_unsupportedAccess = true;
		return;
	}
	++_dmcBytesPlayed;
	if(_dmcReads) {
		_dmcReads->push_back({ _profile.DmcWindowStart() + (address & (_profile.IsVrc6() ? 0x1FFFu : 0x3FFFu)), value });
	}
}
