#include "pch.h"
#ifdef LIBRETRO
#include "PCE/PceTurboAudio.h"
#include "PCE/PceConsole.h"
#include "PCE/PceCpu.h"
#include "PCE/PceMemoryManager.h"
#include "PCE/PceTimer.h"
#include "PCE/CdRom/PceCdRom.h"
#include "PCE/PceVdc.h"
#include "NES/NesTurboAudioStorage.h"
#include "Shared/MessageManager.h"

PceTurboAudio::PceTurboAudio(PceConsole& console) :
	_console(console), _memory(*console._memoryManager),
	_cpu(console._emu, &_memory), _psg(console._emu, nullptr)
{
	_cpu._turbo = this;
	_cd = console.GetRomFormat() == RomFormat::PceCdRom;
	if(_cd) {
		_overlay.resize(0x20 * 0x2000);
		return;
	}
	_hash = console._turboImageHash;
	NesTurboAudioStorage storage(_hash);
	_generation = storage.Generation();
	if(storage.IsValid()) {
		std::istringstream input(storage.Profile());
		string tag, hash;
		if(input >> tag >> hash >> _key && _key && _key < 2 * Timer &&
			((_key >> 16) & 255) < 128 && storage.Profile() == Profile()) {
			_verified = true;
		} else _key = 0;
	}
}

PceTurboAudio::~PceTurboAudio()
{
	Stop();
	_console._cpu->_turbo = nullptr;
}

string PceTurboAudio::Profile() const
{
	return "MesenPceTurboAudio1\n" + _hash + "\n" + std::to_string(_key) + "\n";
}

void PceTurboAudio::Stop()
{
	_console._psg->_cdDriverWrite = false;
	_console._psg->_cdTimer = nullptr;
	_console._psg->_muted = _console._psg->_cdOutput != nullptr;
	_playing = false;
	_timerWorker = 0;
	if(_cd) {
		_console._cdrom->GetAdpcm().SetDriverWrite(false);
		_console._cdrom->GetAdpcm().ReleaseClip();
	}
	_depth = _missed = 0;
	_stack.clear();
}

void PceTurboAudio::Begin(unsigned speed, bool analyze, bool playback)
{
	_analyze = analyze && !_verified;
	if(!_analyze && !_verified) {
		_key = _samples = _matches = 0;
		_common.clear();
		_heard = false;
	}
	_budget = 60000;
	_first = true;
	_tick = false;
	_invalid = false;
	if(_wait || _console._emu->IsDebugging()) {
		if(_wait) _wait--;
		Stop();
		_console._cpu->_turbo = nullptr;
		return;
	}
	if(_playing && !playback) Stop();
	if(!_playing && playback && _verified && speed != 100) {
		auto& timer = _console._timer->GetState();
		auto& psg = _console._psg->GetState();
		if((_key & Timer) ? TimerReady() : (psg.LeftVolume || psg.RightVolume)) {
			if(!_cd || !(_key & Timer)) SnapshotRam();
			if(!_cd) _psg.CopyPlaybackState(*_console._psg);
			_start = _console.GetMasterClock();
			_nextIrq = (_cd ? _console._psg->_cdClock : _start) + timer.Scaler + timer.Counter * 3072;
			_reload = timer.ReloadValue;
			_console._psg->_muted = true;
			_playing = true;
		}
	}
	_origin = _console.GetMasterClock();
	_console._cpu->_turbo = (_analyze || _playing) ? this : nullptr;
	if(!_analyze && !_playing) Stop();
}

// Intersect the call paths of all PSG writes over several frames.
// Use both the logical address and the mapped bank. A timer handler
// owns its divider and must be replayed from the vector, including
// invocations that change counters without touching the PSG.
void PceTurboAudio::Discover()
{
	if(_common.empty() && !_heard) {
		for(auto entry : _stack) {
			if(entry.Key & Timer) {
				_common = {entry.Key};
				break;
			}
			if(entry.Key && (entry.Key >> 16) < (_cd ? 0x88u : 0x80u)) _common.push_back(entry.Key);
		}
	} else {
		_common.erase(std::remove_if(_common.begin(), _common.end(), [&](uint32_t key) {
			return std::none_of(_stack.begin(), _stack.end(), [&](Entry e) { return e.Key == key; });
		}), _common.end());
	}
	_heard = true;
}

// Dragon Slayer: The Legend of Heroes uses separate PSG and sample
// callbacks. Check both jump targets and the BIOS dispatch in the current
// overlay; a matching RAM address alone must never enable this path.
bool PceTurboAudio::HasSampleWorker() const
{
	if(!_cd || !_playing || _key != 0x726003 ||
		_memory._state.Mpr[4] != 0x73 || _memory._state.Mpr[7] != 0) return false;
	const uint8_t* code = _memory._readBanks[0x72];
	return code[3] == 0x4C && code[4] == 0xF6 && code[5] == 0x63 &&
		code[12] == 0x4C && code[13] == 0x0F && code[14] == 0x72 &&
		code[0x1273] == 0x20 && code[0x1274] == 0x3C && code[0x1275] == 0xE0;
}

bool PceTurboAudio::SampleBiosCall(uint16_t target)
{
	auto& samples = _console._cdrom->GetAdpcm();
	auto& cpu = _cpu.GetState();
	switch(target) {
		case 0xE03C: // AD_PLAY
			if(_ram[0xFE] || _ram[0xFF] > 15) return false;
			samples.PlayClip(_ram[0xFA] | (_ram[0xFB] << 8), _ram[0xF8] | (_ram[0xF9] << 8), _ram[0xFF]);
			break;
		case 0xE042: // AD_STOP
			samples.PlayClip(0, 0, 0);
			break;
		case 0xE045: // AD_STAT
			cpu.X = 0;
			break;
		default: return false;
	}
	cpu.A = target == 0xE045 && samples.ClipPlaying() ? 8 : 0;
	cpu.PS = (cpu.PS & ~0x82) | (cpu.A ? 0 : 2);
	cpu.PC += 3;
	return true;
}

void PceTurboAudio::Call(const PceCpuState& state, uint16_t vector)
{
	if(_invalid) return;
	if(_stack.size() >= 96) { _invalid = true; return; }
	uint32_t key = state.PC | (uint32_t(_memory._state.Mpr[state.PC >> 13]) << 16);
	if(vector) key = vector == 0xFFFA ? (key | Timer) : 0;
	_stack.push_back({key, state.SP});
	if(!key || _depth) return;
	if(key == 0x72600C && HasSampleWorker()) {
		_depth = (unsigned)_stack.size();
		_console._cdrom->GetAdpcm().SetDriverWrite(true);
		if(_first && _tick) Execute(state);
		return;
	}
	// A BIOS interrupt can defer the timer worker to the video IRQ.
	// Its writes still belong to the isolated player, not to game input.
	if(key != _key) {
		if(key != _timerWorker) return;
		if(std::none_of(_stack.begin(), _stack.end(), [](Entry e) { return !e.Key; })) return;
	}
	_depth = (unsigned)_stack.size();
	if(_cd && _playing) {
		if((_key & Timer) && !_console._psg->_cdTimer) {
			// A toggle can land halfway through a timer handler. Its
			// temporary bank mapping and cursors are not a valid entry
			// state. Start at the next live interrupt instead.
			SnapshotRam();
			_console._psg->_cdTimer = this;
		}
		_console._psg->_cdDriverWrite = true;
	}
	if(_analyze) {
		SnapshotRam();
		_reload = _console._timer->GetState().ReloadValue;
		_index = 0;
		Execute(state);
	} else if(_playing && !(_key & Timer) && _first && !_tick) {
		_tick = true;
		Execute(state);
		Render(_start + (_console.GetMasterClock() - _origin));
	}
}

void PceTurboAudio::Return(uint8_t sp)
{
	// Unwind tail calls as well as ordinary RTS and RTI.
	while(!_stack.empty() && uint8_t(sp - _stack.back().Sp - 1) < 128) {
		if(_stack.size() == _depth) {
			_depth = 0;
			if(_cd) {
				_console._psg->_cdDriverWrite = false;
				_console._cdrom->GetAdpcm().SetDriverWrite(false);
			}
			if(_analyze) Verify();
		}
		_stack.pop_back();
	}
}

void PceTurboAudio::Verify()
{
	if(_invalid || _index != _events.size()) { _invalid = true; return; }
	if(_events.empty() || ++_matches < 12) return;
	_verified = true;
	_analyze = false;
	// Disc programs can replace code in place. Verify again after a reload.
	if(_cd) return;
	NesTurboAudioSaveOptions options;
	options.ExpectedHash = &_generation;
	if(NesTurboAudioStorage(_hash).Save(Profile(), {}, options).empty()) {
		MessageManager::Log("[PCE Turbo] Could not save audio profile");
	} else {
		MessageManager::DisplayMessage("PCE Turbo", "Normal-speed audio profile ready");
	}
}

void PceTurboAudio::SnapshotRam()
{
	memcpy(_ram, _memory._workRam, sizeof(_ram));
	if(_cd) {
		for(unsigned bank = 0x68; bank <= 0x87; ++bank) {
			if(auto* dest = OverlayByte(bank, 0)) memcpy(dest, _memory._readBanks[bank], 0x2000);
		}
	}
}

uint8_t* PceTurboAudio::OverlayByte(uint8_t bank, uint16_t offset)
{
	if(!_cd || bank < 0x68 || bank > 0x87 || !_memory._writeBanks[bank]) return nullptr;
	return &_overlay[(bank - 0x68) * 0x2000 + offset];
}

void PceTurboAudio::ObserveWrite(uint16_t addr, uint8_t value)
{
	if(_invalid) return;
	uint8_t bank = _memory._state.Mpr[addr >> 13];
	addr &= 0x1FFF;
	if(bank != 0xFF) {
		// All game commands, including repeated writes of the same song
		// number, reach the private driver. Its own cursors stay private.
		if(_playing && !_depth) {
			if(bank >= 0xF8 && bank <= 0xFB) _ram[addr] = value;
			else if(auto* dest = OverlayByte(bank, addr)) *dest = value;
		}
		return;
	}
	if(addr == 0xC00 && _playing && !_depth && (_key & Timer)) _reload = value & 127;
	if(addr < 0x800 || addr >= 0xC00) return;
	uint8_t reg = addr & 15;
	// A direct sample stream needs a separate transfer clock. Avoid
	// replaying it at the video frame rate as ordinary wavetable data.
	if(reg == 6 && _console._psg->GetState().ChannelSelect < 6) {
		auto& ch = _console._psg->GetChannelState(_console._psg->GetState().ChannelSelect);
		if(ch.DdaEnabled && ch.Enabled) { _invalid = true; return; }
	}
	if(_cd && _playing && (_key & Timer) && !_timerWorker && _depth && _stack.size() > _depth &&
		_stack[_depth - 1].Key == _key && (_stack[_depth].Key >> 16) == 0xF8) {
		// Learn only a direct call into work RAM on the verified PSG path.
		_timerWorker = _stack[_depth].Key;
	}
	if(_analyze) {
		if(!_key) Discover();
		else if(_depth) {
			if(_index >= _events.size() || _events[_index].Reg != reg || _events[_index].Value != value) _invalid = true;
			else _index++;
		}
	} else if(!_cd && _playing && !_depth) {
		_psg.Write(reg, value);
	}
}

void PceTurboAudio::Execute(const PceCpuState& state)
{
	_bus = _memory._state;
	_cpu.GetState() = state;
	_events.clear();
	_cycles = 0;
	bool sampleWorker = HasSampleWorker();
	// Enforce cycle and instruction limits even on corrupt profiles.
	while(_budget && _cycles < PceConstants::ClockPerScanline * 263 && !_invalid) {
		_budget--;
		uint16_t pc = _cpu.GetState().PC;
		uint8_t op = Read(pc, MemoryOperationType::ExecOpCode);
		if(_cpu.GetState().SP == state.SP && op == ((_key & Timer) ? 0x40 : 0x60)) return;
		// Both callbacks can stop or query samples. Handle only the
		// supported BIOS calls, without touching the live CD controller.
		if(sampleWorker && op == 0x20) {
			uint16_t target = Read(pc + 1, MemoryOperationType::Read) | (Read(pc + 2, MemoryOperationType::Read) << 8);
			if(target >= 0xE000) {
				if(!SampleBiosCall(target)) break;
				continue;
			}
		}
		if(op == 0x00 || op == 0x03 || op == 0x13 || op == 0x23) break; // BRK or VDC
		_cpu.Exec();
	}
	_invalid = true;
}

uint8_t PceTurboAudio::Read(uint16_t addr, MemoryOperationType type)
{
	uint8_t bank = _bus.Mpr[addr >> 13];
	addr &= 0x1FFF;
	if(_cd) {
		if(auto* src = OverlayByte(bank, addr)) return *src;
		if(bank >= 0x40 && bank <= 0x43) _invalid = true;
	}
	if(bank < 128) return _memory._readBanks[bank][addr];
	if(bank >= 0xF8 && bank <= 0xFB) return _ram[addr];
	// Some noise channels use a null wave pointer. The 32-byte copy
	// then reads VDC port mirrors. Never acknowledge a video IRQ or
	// increment the live VRAM address on behalf of the private CPU.
	if(bank == 0xFF && addr < 32 && type == MemoryOperationType::Read) {
		_cycles += 3;
		auto& video = _console._vdc->GetState();
		if((addr & 3) == 2) return uint8_t(video.ReadBuffer);
		if((addr & 3) == 3) return uint8_t(video.ReadBuffer >> 8);
		return 0;
	}
	// Mixed PSG/ADPCM drivers poll the BIOS status ports. Reading
	// $1803 through the live bus would lock backup RAM.
	if(_cd && bank == 0xFF) {
		auto& cd = _console._cdrom->GetState();
		auto& audio = _console._cdrom->GetAdpcmState();
		switch(addr) {
			case 0x1803: return cd.ActiveIrqs | (cd.ReadRightChannel ? 0 : 2);
			case 0x180C: return (audio.EndReached ? 1 : 0) | (audio.WriteClockCounter ? 4 : 0) |
				(audio.Playing ? 8 : 0) | (audio.ReadClockCounter ? 0x80 : 0);
			case 0x180D: return audio.Control;
		}
	}
	if(type != MemoryOperationType::DummyRead) _invalid = true;
	return 0xFF;
}

void PceTurboAudio::Write(uint16_t addr, uint8_t value)
{
	if(_invalid) return;
	uint8_t bank = _bus.Mpr[addr >> 13];
	addr &= 0x1FFF;
	if(bank >= 0xF8 && bank <= 0xFB) _ram[addr] = value;
	else if(auto* dest = OverlayByte(bank, addr)) *dest = value;
	else if(bank == 0xFF && addr >= 0x800 && addr < 0xC00 && _events.size() < 2048) {
		_events.push_back({_cycles, uint8_t(addr & 15), value});
	} else if(bank == 0xFF && (_key & Timer) && addr == 0x0C00) {
		_reload = value & 127;
	} else if(bank != 0xFF || !(_key & Timer) || addr != 0x1403) _invalid = true;
}

uint8_t PceTurboAudio::ReadMpr(uint8_t mask)
{
	if(mask) {
		_bus.MprReadBuffer = 0;
		for(unsigned i = 0; i < 8; i++) if(mask & (1 << i)) _bus.MprReadBuffer |= _bus.Mpr[i];
	}
	return _bus.MprReadBuffer;
}

void PceTurboAudio::WriteMpr(uint8_t mask, uint8_t value)
{
	if(mask) _bus.MprReadBuffer = value;
	for(unsigned i = 0; i < 8; i++) if(mask & (1 << i)) _bus.Mpr[i] = value;
}

void PceTurboAudio::Render(uint64_t at)
{
	if(_invalid) return;
	// The CD output PSG clocks the mixer for CD-DA and ADPCM too.
	// Replace only writes from the verified routine on that PSG.
	if(_cd) {
		auto& output = _console._psg->_cdOutput;
		if(!output) return;
		for(auto event : _events) {
			if(_key & Timer) output->_privateClock = std::max(output->_privateClock, at + event.Clock);
			output->Write(event.Reg, event.Value);
		}
		return;
	}
	for(auto event : _events) {
		_psg._privateClock = std::max(_psg._privateClock, at + event.Clock);
		_psg.Write(event.Reg, event.Value);
	}
}

bool PceTurboAudio::TimerReady() const
{
	// Never dispatch a cached vector after the game has remapped it.
	return _console._timer->GetState().Enabled &&
		_memory._state.Mpr[7] == ((_key >> 16) & 255) &&
		(_memory.DebugRead(0xFFFA) | (_memory.DebugRead(0xFFFB) << 8)) == uint16_t(_key);
}

void PceTurboAudio::RunTimer(uint64_t end)
{
	// The divider takes the current reload before raising the IRQ.
	// A tempo change in the handler applies to the following period.
	while(_nextIrq < end && !_invalid) {
		uint64_t at = _nextIrq;
		_nextIrq += (_reload + 1) * 3072;
		PceCpuState irq = {};
		irq.PC = uint16_t(_key);
		irq.SP = 0xFC;
		irq.PS = PceCpuFlags::Interrupt;
		Execute(irq);
		Render(at);
	}
}

void PceTurboAudio::EndFrame()
{
	if(_analyze && _heard && !_key) {
		_heard = false;
		if(_common.empty()) _samples = 0;
		else if(++_samples >= 8) {
			_key = _common.back();
			_common.clear();
			_samples = 0;
		}
	}
	if(_playing && _first) {
		uint64_t end = _start + _console.GetMasterClock() - _origin;
		if(_key & Timer) {
			if(!TimerReady()) _invalid = true;
			if(!_cd) RunTimer(end);
			_tick = !_cd || _console._psg->_cdTimer;
		}
		if(!_cd) {
			_psg._privateClock = std::max(end, _psg._privateClock);
			_psg.Run();
			_psg.PlayQueuedAudio();
		}
		_start = end;
		if(_tick) _missed = 0;
		else _missed++;
	}
	_first = false;
	if(_invalid || _missed > 3) {
		Stop();
		_heard = false;
		if(_cd) {
			_verified = false;
		}
		if(!_verified) {
			_key = _matches = _samples = 0;
			_common.clear();
		}
		_wait = 15;
		_console._cpu->_turbo = nullptr;
	}
}
#endif
