#include "pch.h"
#ifdef LIBRETRO
#include "GBA/GbaTurboAudio.h"
#include "GBA/GbaConsole.h"
#include "GBA/GbaDmaController.h"
#include "GBA/GbaTimer.h"
#include "NES/NesTurboAudioStorage.h"
#include "Shared/MessageManager.h"
#include "Utilities/sha1.h"

namespace
{
	constexpr uint32_t Magic = 0x68736D53; // MP2K SoundInfo and MusicPlayerInfo lock
	constexpr uint32_t InfoPtr = 0x03007FF0;
	constexpr uint32_t Rom = 0x08000000;
	constexpr uint32_t FrameCycles = 1232 * 228;
	constexpr unsigned Pcm = 0x350, BankSize = 0x630;
	unsigned Width(GbaAccessModeVal mode)
	{
		return mode & GbaAccessMode::Word ? 4 : mode & GbaAccessMode::HalfWord ? 2 : 1;
	}
}

GbaTurboAudio::GbaTurboAudio(GbaConsole& live) : _live(live)
{
	_hash = SHA1::GetHash(live._prgRom, live._prgRomSize);
	NesTurboAudioStorage storage(_hash);
	_generation = storage.Generation();
	if(storage.IsValid() && !storage.Profile().empty()) {
		std::istringstream in(storage.Profile());
		string tag, hash, driver;
		in >> tag >> hash >> driver >> _base >> _alternate;
		_fusion = driver == "Fusion";
		if(driver == "Direct") _driver = DetectDriver(_base);
		if(in && storage.Profile() == Profile() && (_driver != Driver::Standard ? _alternate == CommandAddress()
			: _fusion ? !_alternate && FusionSignature(_base)
			: Signature(_base, false) && (!_alternate || Signature(_alternate, true)))) {
			_verified = _scanned = true;
		} else {
			_base = _alternate = 0;
			_fusion = false;
			_driver = Driver::Standard;
		}
	}
}

GbaTurboAudio::~GbaTurboAudio()
{
	Stop();
}

string GbaTurboAudio::Profile() const
{
	return "MesenGbaTurboAudio1\n" + _hash + (_driver != Driver::Standard ? "\nDirect " : _fusion ? "\nFusion " : "\nMP2K ") + std::to_string(_base) + " " + std::to_string(_alternate) + "\n";
}

bool GbaTurboAudio::Signature(uint32_t pc, bool alternate) const
{
	uint32_t offset = pc - Rom;
	if((pc & 3) || offset >= _live._prgRomSize || _live._prgRomSize - offset < 132) return false;
	const uint8_t* rom = _live._prgRom + offset;
	if(alternate) {
		// Later Camelot variant checks the stack first, then mixes into
		// external buffers. The block offset uses either LSL #1 or MOV.
		if(!memcmp(rom, "\x05\xA1\x0D\xC9\x69\x46\x81\x42", 8)) {
			return _live._prgRomSize - offset >= 136 &&
				!memcmp(rom+28, "Smsh\xF0\x7F\x00\x03", 8) &&
				!memcmp(rom+76, "\x0A\x4D\x0D\x4C\x64\x78", 6) &&
				(!memcmp(rom+90, "\x5A\x00\x4A\x43", 4) ||
				 !memcmp(rom+90, "\x1A\x1C\x4A\x43", 4));
		}
		// Alternate mixer with reversed literal pool (Camelot).
		return !memcmp(rom, "\x1B\x48\x00\x68\x19\x4A\x03\x68\x9A\x42\x01\xD0", 12) &&
			!memcmp(rom+108, "Smsh\xF0\x7F\x00\x03", 8);
	}
	// SoundMain: load SoundInfo, compare the lock, enter the RAM mixer.
	return !memcmp(rom, "\x1A\x48\x00\x68\x1A\x4A\x03\x68\x9A\x42\x00\xD0", 12) &&
		!memcmp(rom+108, "\xF0\x7F\x00\x03Smsh", 8) &&
		!memcmp(rom+124, "\x50\x03\x00\x00\x30\x06\x00\x00", 8);
}

void GbaTurboAudio::Scan()
{
	_scanned = true;
	for(uint32_t i = 0; i + 132 <= _live._prgRomSize; i += 4) {
		if(_live._prgRom[i] == 0xF0 || (_live._prgRom[i] == 0x00 && _live._prgRom[i+1] == 0xB5)) {
			_driver = DetectDriver(Rom+i);
			if(_driver != Driver::Standard) {
				_base = Rom+i;
				_alternate = CommandAddress();
				return;
			}
		}
		if(_live._prgRom[i] == 0x70 && FusionSignature(Rom+i)) {
			_fusion = true;
			_base = Rom+i;
			_alternate = 0;
			return;
		}
		if(_live._prgRom[i] == 0x1A && Signature(Rom+i, false)) _base = Rom+i;
		if((_live._prgRom[i] == 0x1B || _live._prgRom[i] == 5) && Signature(Rom+i, true)) _alternate = Rom+i;
	}
}

uint8_t* GbaTurboAudio::Ram(uint32_t addr, bool live)
{
	if(addr - 0x02000000 < sizeof(_ewram)) return (live ? _live._extWorkRam : _ewram) + (addr & 0x3FFFF);
	if(addr - 0x03000000 < sizeof(_iwram)) return (live ? _live._intWorkRam : _iwram) + (addr & 0x7FFF);
	return nullptr;
}

uint32_t GbaTurboAudio::Word(uint32_t addr, bool live)
{
	uint32_t value = 0;
	if(auto p = Ram(addr & ~3u, live)) memcpy(&value, p, 4);
	return value;
}

uint32_t GbaTurboAudio::PrivateRead(GbaAccessModeVal mode, uint32_t addr, bool code)
{
	unsigned size = Width(mode), shift = (addr & (size - 1)) * 8;
	addr &= ~(size - 1);
	uint32_t v = 0;
	if(auto p = Ram(addr)) {
		memcpy(&v, p, size);
	} else if(_fusion && addr < GbaConsole::BootRomSize) {
		memcpy(&v, _live._bootRom + addr, size);
	} else if(addr - Rom < _live._prgRomSize && size <= _live._prgRomSize - (addr - Rom)) {
		memcpy(&v, _live._prgRom + (addr - Rom), size);
	} else if(!code && addr - 0x04000060 < 0x40) {
		for(unsigned i = 0; i < size; i++) v |= uint32_t(_apu.ReadRegister((addr & 255) + i)) << (8 * i);
	} else if(Brownie() && !code && addr == 0x04000200) {
		v = _irqMask;
	} else if(Brownie() && !code && (addr == 0x040000C6 || addr == 0x040000D2)) {
		v = _timers[addr == 0x040000D2].Dma ? 0xF640 : 0;
	} else if(!code && addr == 0x040000DC) {
		v = 0; // immediate DMA completed
	} else if(!code && addr == 0x04000006) {
		v = 160; // Constant VCOUNT; bound execution by instructions instead.
	} else {
		_invalid = true;
	}
	bool sign = mode & GbaAccessMode::Signed;
	if(sign && size == 1) v = (int8_t)v;
	if(sign && size == 2) v = (int16_t)v;
	if(shift && !(mode & GbaAccessMode::NoRotate)) return sign ? uint32_t(int32_t(v) >> shift) : (v >> shift) | (v << (32-shift));
	return v;
}

void GbaTurboAudio::PrivateWrite(GbaAccessModeVal mode, uint32_t addr, uint32_t value)
{
	unsigned size = Width(mode);
	addr &= ~(size - 1);
	if(auto p = Ram(addr)) {
		if(!_playing) {
			for(unsigned i = 0; i < 2; i++) {
				if(_buffer[i] && addr - _buffer[i] < _length && memcmp(p, &value, size)) {
					_changed[i] = true;
				}
			}
		}
		memcpy(p, &value, size);
	} else if(addr - 0x04000060 < (Brownie() ? 0x48u : 0x40u)) {
		// Keep PSG writes in order within SoundMain. The isolated CPU
		// has no cycle counter. Approximate ROM instruction latency and
		// never advance past the current output frame.
		if(_playing && _target && !Brownie() && !_fusion && addr < 0x04000084) {
			uint64_t elapsed = _live.GetMasterClock() - _start + 4ULL * (_routineBudget - _budget);
			Advance(std::min(_target, _target - FrameCycles + elapsed));
		}
		for(unsigned i = 0; i < size; i++) _apu.WriteRegister(mode, (addr & 255) + i, uint8_t(value >> (i * 8)));
	} else if(Brownie()) {
		CustomWrite(addr, value);
	} else if(size == 4 && (addr == 0x040000D4 || addr == 0x040000D8)) {
		_dma[(addr - 0x040000D4) / 4] = value;
	} else if(addr == 0x040000DC && size == 4 && (value & 0xFFFF) <= 1024 &&
		((value >> 16) == 0x8400 || (_fusion && ((value >> 16) == 0x8500 || (value >> 16) == 0x8100)))) {
		// DMA3 either fetches samples or clears a player's tracks
		// with a fixed source. All destinations are private RAM.
		bool word = value & 0x04000000;
		auto width = word ? GbaAccessMode::Word : GbaAccessMode::HalfWord;
		for(unsigned i = 0; i < (value & 0xFFFF) && !_invalid; i++) {
			unsigned offset = i * (word ? 4 : 2);
			auto sample = PrivateRead(width, _dma[0] + ((value & 0x01000000) ? 0 : offset), false);
			if(!Ram(_dma[1]+offset)) { _invalid = true; break; }
			PrivateWrite(width, _dma[1]+offset, sample);
		}
	} else {
		_invalid = true;
	}
}

bool GbaTurboAudio::Run(const GbaCpuState& cpu)
{
	_routineBudget = _budget;
	StartRoutine(cpu);
	const auto& state = PeekState();
	uint32_t end = cpu.R[14] & ~1u;
	uint32_t failure = 0;
	if(cpu.Pipeline.Execute.Address == _alternate && HasPostMix()) {
		// This driver returns intermediate samples. Its caller checks r0
		// then calls the ARM output stage in IWRAM. Run both stages and
		// compare the live buffers at the same point after the second call.
		uint32_t offset = end - Rom;
		if(offset >= _live._prgRomSize || _live._prgRomSize - offset < 12) {
			_invalid = true;
			return false;
		}
		auto call = _live._prgRom + offset;
		if(!memcmp(call, "\x00\x28", 2) && call[3] == 0xD0 && call[2] < 128) {
			// A BEQ skips the error handler to the post-mix call. On
			// failure stop before entering the caller's wait loop.
			unsigned delta = 6 + 2 * call[2];
			if(delta + 8 > _live._prgRomSize - offset ||
				memcmp(call + delta, "\x08\x20", 2) || call[delta+3] != 0x4C ||
				memcmp(call + delta + 4, "\xA6\x46\x00\xF8", 4)) {
				_invalid = true;
				return false;
			}
			failure = end + 4;
			end += delta + 8;
		} else if(memcmp(call, "\x00\x28\x03\xD1", 4) || call[5] != 0x4B ||
			memcmp(call + 6, "\x08\x20\x9E\x46\x00\xF8", 6)) {
			_invalid = true;
			return false;
		} else {
			end += 12;
		}
	}
	while(_budget && !_invalid) {
		_budget--;
		StepRoutine();
		if(state.Pipeline.Execute.Address == end) return !_invalid;
		if(failure && state.Pipeline.Execute.Address == failure) break;
	}
	_invalid = true;
	return false;
}

bool GbaTurboAudio::HasPostMix() const
{
	// The stack-guarded entry identified by Signature starts with ADR r1.
	return _driver == Driver::Standard && _alternate && _live._prgRom[_alternate - Rom] == 0x05;
}

bool GbaTurboAudio::Routed(unsigned fifo) const
{
	auto& apu = _live._apu->_state;
	return fifo ? apu.EnableLeftB || apu.EnableRightB : apu.EnableLeftA || apu.EnableRightA;
}

// Fusion runs a sequencer followed by a mixer which indexes PCM in
// 16-byte DMA bursts. Identify both routines and their shared SoundInfo.
bool GbaTurboAudio::FusionSignature(uint32_t pc) const
{
	uint32_t offset = pc - Rom;
	if((pc & 3) || offset < 0x397C || offset >= _live._prgRomSize || _live._prgRomSize - offset < 0x414) return false;
	auto entry = _live._prgRom + offset;
	auto mixer = entry - 0x397C;
	return !memcmp(entry, "\x70\xB5\x19\x4C\x19\x4E\x21\x20\x30\x5C\x11\x21", 12) &&
		!memcmp(entry+86, "\xFC\xF7\xDF\xFC\xFC\xF7\x13\xFB", 8) &&
		!memcmp(mixer+38, "\x11\x7C\x53\x7C\x18\x01\x82\x46\x10\x7B", 10) &&
		!memcmp(entry+108, mixer+112, 4) &&
		!memcmp(mixer+0x18C4, "\x00\xB5\x00\x04\x07\x4B\x08\x49", 8) &&
		!memcmp(entry+0x410, "\x1F\xDF\x70\x47", 4);
}

uint32_t GbaTurboAudio::SoundInfo()
{
	if(_driver != Driver::Standard) return _buffer[0];
	if(!_fusion) return Word(InfoPtr, true);
	uint32_t info;
	memcpy(&info, _live._prgRom + (_base - Rom) + 108, 4);
	return info;
}

bool GbaTurboAudio::ReadyFusion()
{
	uint32_t info = SoundInfo();
	if((info & 3) || !Ram(info, true) || !Ram(info + 0x1823, true)) return false;
	auto data = Ram(info, true);
	auto& timer = _live._timer->GetState().Timer[0];
	unsigned samples = Word(info+20, true);
	_length = data[14] * 16;
	_counter = info + 16;
	if(!timer.Enabled || timer.PrescaleMask || samples != data[12] * 16u ||
		data[13] < 2 || samples * data[13] != _length || _length > 0x600 ||
		data[16] >= data[14] || data[17] >= data[14] ||
		samples * (65536 - timer.ReloadValue) != FrameCycles ||
		_live._apu->_state.TimerA || _live._apu->_state.TimerB) return false;
	for(unsigned i = 0; i < 2; i++) {
		auto& ch = _live._dmaController->GetState().Ch[1+i];
		_buffer[i] = info + 0xC24 + i * 0x600;
		if(!Routed(i) || !ch.Enabled || ch.Trigger != GbaDmaTrigger::Special ||
			ch.Source != _buffer[i] || ch.Destination != 0x040000A0 + i * 4) return false;
	}
	return true;
}

bool GbaTurboAudio::FusionCommand(uint32_t pc, uint32_t caller) const
{
	// Mirror external calls into the song, effect and fade interfaces.
	// Internal calls are already executed by the private sequencer.
	uint32_t mixer = _base - 0x397C;
	if(caller - mixer < 0x3D90) return false;
	switch(pc - mixer) {
		case 0x18C4: case 0x18F0: case 0x192C: case 0x19A0:
		case 0x1A0C: case 0x1A4C: case 0x1B60: case 0x1C8C:
		case 0x266C: case 0x26C8: case 0x270C: case 0x2898:
		case 0x28C4: case 0x2900: case 0x294C: case 0x2A7C:
		case 0x2C98: case 0x2CF0: case 0x2D4C: case 0x2DA8:
		case 0x2DE8: case 0x2E08: case 0x2E58: case 0x2EA8:
		case 0x2ED0: case 0x2EFC: case 0x3838:
			return true;
	}
	return false;
}

bool GbaTurboAudio::Ready()
{
	if(_driver != Driver::Standard) return ReadyCustom();
	if(_fusion) return ReadyFusion();
	auto info = Word(InfoPtr, true);
	if(!Ram(info, true) || !Ram(info + Pcm + BankSize * 2 - 1, true) || (info & 3) || Word(info, true) != Magic) return false;
	unsigned frames = *Ram(info + 11, true);
	auto samples = Word(info + 16, true);
	auto& timer = _live._timer->GetState().Timer[0];
	if(!timer.Enabled || timer.PrescaleMask || frames < 2 || samples < 64 || samples > BankSize / frames) return false;

	uint32_t pcm = info + Pcm;
	_counter = info + 4;
	unsigned scale = 1;
	if(HasPostMix()) {
		// LDR r5 and LDR r4 at offsets 76 and 78 select the external
		// PCM base and the block index at byte 1 of a separate structure.
		const uint8_t* mixer = _live._prgRom + (_alternate - Rom);
		memcpy(&pcm, mixer + 120, 4);
		memcpy(&_counter, mixer + 132, 4);
		_counter++;
		scale = mixer[90] == 0x5A ? 2 : 1;
	}
	if(!Ram(_counter, true) || *Ram(_counter, true) > frames ||
		samples * scale * (65536 - timer.ReloadValue) != FrameCycles) return false;
	_length = samples * scale * frames;
	auto& dma = _live._dmaController->GetState();
	for(unsigned i = 0; i < 2; i++) {
		_buffer[i] = 0;
		if(!Routed(i)) continue; // The other DMA may be used by the display.
		auto& ch = dma.Ch[1+i];
		uint32_t addr = pcm + i * BankSize * scale;
		if(!Ram(addr, true) || !Ram(addr + _length - 1, true) || (addr & 3) ||
			(i ? _live._apu->_state.TimerB : _live._apu->_state.TimerA) ||
			!ch.Enabled || ch.Trigger != GbaDmaTrigger::Special || ch.Source != addr ||
			ch.Destination != 0x040000A0 + i * 4) return false;
		_buffer[i] = addr;
	}
	return _buffer[0] || _buffer[1];
}

void GbaTurboAudio::Copy()
{
	memcpy(_ewram, _live._extWorkRam, sizeof(_ewram));
	memcpy(_iwram, _live._intWorkRam, sizeof(_iwram));
	_info = SoundInfo();
	_apu.CopyPlaybackState(*_live._apu);
	_invalid = false;
	if(Brownie()) { CopyCustom(); return; }
	for(unsigned i = 0; i < 2; i++) {
		if(!_buffer[i]) continue;
		auto& ch = _live._dmaController->GetState().Ch[1+i];
		_source[i] = (ch.SrcLatch - ch.Source) % _length;
	}
	auto& timer = _live._timer->GetState().Timer[0];
	_period = 65536 - timer.ReloadValue;
	_nextSample = _apu._privateClock + 65536 - timer.Timer;
}

void GbaTurboAudio::Advance(uint64_t until)
{
	if(until < _apu._privateClock) return;
	if(Brownie()) { AdvanceCustom(until); return; }
	while(_nextSample <= until) {
		_apu._privateClock = _nextSample;
		_apu.Run();
		for(unsigned i = 0; i < 2; i++) {
			if(!_buffer[i]) continue;
			auto& fifo = _apu._fifo[i];
			if(fifo.Size() <= 3) {
				auto data = Ram(_buffer[i]);
				for(unsigned j = 0; j < 16; j++) {
					fifo.Push(data[_source[i]], j & 3, (j & 3) == 3);
					if(++_source[i] == _length) _source[i] = 0;
				}
			}
			auto& sample = i ? _apu._state.DmaSampleB : _apu._state.DmaSampleA;
			sample = int8_t(fifo.Pop());
		}
		_nextSample += _period;
	}
	_apu._privateClock = until;
	_apu.Run();
}

void GbaTurboAudio::Begin(unsigned speed, bool analyze, bool playback)
{
	if(analyze && !_scanned) Scan();
	_analyze = analyze;
	_budget = 150000;
	if(!analyze) _return = 0;
	if(_wait) { _wait--; return; }
	if(!playback || !_verified || !_base || _live._emu->IsDebugging()) {
		Stop();
		return;
	}
	// Keep the independent timeline after toggling back to 1x.
	if(!_playing && (speed == 100 || !Ready())) return;
	if(!_playing) {
		Copy();
		_apu._muted = false;
		_first = true;
		_playing = true;
		_live._apu->_muted = true;
	}
	_start = _live.GetMasterClock();
	_target = _apu._privateClock + FrameCycles;
	_tick = false;
	_calls = 0;
	_lastFadeReturn = 0;
}

void GbaTurboAudio::Stop()
{
	_live._apu->_muted = false;
	_playing = false;
	_return = 0;
	_missed = 0;
}

void GbaTurboAudio::Enter(const GbaCpuState& cpu)
{
	uint32_t pc = cpu.Pipeline.Execute.Address;
	if(pc != _base && pc != _alternate) {
		if(_fusion) {
			if(++_calls > 64) _invalid = true;
			if(!_invalid) Run(cpu);
			return;
		}
		uint32_t player = cpu.R[0];
		if(_invalid || (player & 3) || !Ram(player) || Word(player+52) != Magic) return;

		// SoundMain already ran the first fade step on the private bus.
		// On the remaining game frames, run just MP2K's FadeOutBody so
		// the outgoing song reaches silence before the game replaces it.
		// Both live locks are held during this internal call. Check the
		// fade counters and song before using the driver's Thumb routine.
		uint32_t lock = Word(_info, true);
		if(lock == Magic+1) {
			if(_target || Word(player+52, true) != Magic+1 || Word(_info) != Magic) return;
			uint32_t counters = Word(player+36); // fade interval and remaining ticks
			if(!(counters & 0xFFFF) || counters != Word(player+36, true) || Word(player) != Word(player, true)) return;
			static constexpr uint8_t fade[] = {
				0xF0, 0xB5, 0x06, 0x1C, 0xB1, 0x8C, 0x00, 0x29,
				0x5B, 0xD0, 0xF0, 0x8C, 0x01, 0x38, 0xF0, 0x84
			};
			uint32_t offset = pc - Rom;
			if(offset >= _live._prgRomSize || _live._prgRomSize-offset < sizeof(fade) ||
				memcmp(_live._prgRom + offset, fade, sizeof(fade))) return;
			if(++_calls > 64) { _invalid = true; return; }
			Run(cpu);
			return;
		}

		// Public player commands (start, stop, volume, pitch and fade)
		// take MusicPlayerInfo in r0 and run outside SoundMain.
		if(lock != Magic || Word(player+52, true) != Magic) return;
		if(++_calls > 64) { _invalid = true; return; }
		// A RAM song header can change between cries or synthesized effects.
		// Copy its fixed fields and track pointers, never the player cursor.
		uint32_t song = cpu.R[1];
		if(auto header = Ram(song, true)) {
			unsigned size = 8 + std::min<unsigned>(header[0], 16) * 4;
			if(Ram(song + size - 1) && (Word(song+4, true) - Rom < _live._prgRomSize)) {
				memcpy(Ram(song), header, size);
			}
		}
		Run(cpu);
		return;
	}
	if(!_playing) {
		if(!_return && !_wait && Ready()) {
			Copy();
			_apu._muted = true;
			_changed[0] = _changed[1] = false;
			if(Run(cpu)) {
				_return = PeekState().Pipeline.Execute.Address;
			} else {
				_matches = 0;
				_wait = 30;
			}
		}
		return;
	}
	// Only the first SoundMain per frontend frame advances the score.
	// Subsequent emulated frames still deliver external player commands.
	if(!_target || _tick || _invalid || (_driver == Driver::Standard && !_fusion && Word(_info,true) != Magic)) return;
	_tick = true;
	Advance(std::min(_target, _target - FrameCycles + _live.GetMasterClock() - _start));
	if(_driver != Driver::Standard) { TickCustom(cpu); return; }
	auto& count = *Ram(_counter);
	// SoundVSync rotates the PCM ring once per display period.
	if(_first) {
		count = *Ram(_counter, true);
		_first = false;
	} else if(_fusion) {
		count = (count + *Ram(_info+12)) % (_length / 16);
	} else {
		count = count > 1 ? count - 1 : *Ram(_info+11);
	}
	Run(cpu);
}

void GbaTurboAudio::EndFrame()
{
	if(!_playing || !_target) return;
	Advance(_target);
	_apu.PlayQueuedAudio();
	_target = 0;
	bool updated = Brownie() && !_invalid ? FinishBrownieFrame() : _tick;
	if(updated) _missed = 0;
	else _missed++;
	if(_invalid || _missed > 3 || !PlaybackValid()) {
		if(_invalid) _wait = 60;
		Stop();
	}
}

bool GbaTurboAudio::PlaybackValid()
{
	if(Brownie()) {
		// Sample timers can stop or retune for individual notes.
		// The RAM mixer must still be present after a scene change.
		return _driver != Driver::Mana || Word(0x03003150, true) == 0xE92D01F0;
	}
	if(_period != 65536u - _live._timer->GetState().Timer[0].ReloadValue) return false;
	if(_driver == Driver::Alpha) {
		auto& dma = _live._dmaController->GetState();
		return dma.Ch[1].Source == _buffer[0] && dma.Ch[2].Source == _buffer[1] &&
			Word(InfoPtr,true) == 0x02000480;
	}
	if(Routed(0) != bool(_buffer[0]) || Routed(1) != bool(_buffer[1]) || SoundInfo() != _info) return false;
	if(_fusion) return Word(_info+20, true) == Word(_info+20) && Word(_info+12, true) == Word(_info+12);
	return Word(_info+16, true) == Word(_info+16) && *Ram(_info+11, true) == *Ram(_info+11);
}

#include "GBA/GbaTurboAudioCustom.inc"

void GbaTurboAudio::Verify()
{
	_return = 0;
	// Compare all selected regions and require a change from the driver.
	// A no-op call with residual samples in RAM is not evidence.
	bool audible = false;
	for(unsigned i = 0; i < 2; i++) {
		if(!_buffer[i]) continue;
		auto addr = _buffer[i];
		auto bytes = Ram(addr);
		if(memcmp(bytes, Ram(addr,true), _length)) {
			_matches = 0;
			return;
		}
		audible |= _changed[i];
	}
	if(!audible || ++_matches < 12) return;
	_verified = true;
	NesTurboAudioSaveOptions options;
	options.ExpectedHash = &_generation;
	if(NesTurboAudioStorage(_hash).Save(Profile(), {}, options).empty()) {
		MessageManager::Log("[GBA Turbo] Could not save audio profile");
	} else {
		MessageManager::DisplayMessage("GBA Turbo", "Normal-speed audio profile ready");
	}
}
#endif
