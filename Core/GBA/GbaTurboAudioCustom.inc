// Custom GBA audio drivers. This file is compiled as part of GbaTurboAudio.cpp.
GbaTurboAudio::Driver GbaTurboAudio::DetectDriver(uint32_t pc) const
{
	uint32_t offset = pc - Rom;
	if((pc & 3) || offset >= _live._prgRomSize) return Driver::Standard;
	auto p = _live._prgRom + offset;
	unsigned remaining = _live._prgRomSize - offset;
	// AlphaDream dispatches the sequencer and the double-buffer
	// mixer together. Check the call targets, PCM addresses and
	// VBlank flag layout, not the unrelated MP2K code elsewhere.
	if(remaining >= 0x179C0C && !memcmp(p, "\x00\xB5\x07\x48\x07\x49\x40\x18\x01\x78\x01\x20", 12) &&
		!memcmp(p+18, "\x79\xF1\x35\xFD\x78\xF1\x29\xFB", 8) &&
		!memcmp(p+0x17866C, "\x20\x4B\x19\x78\x00\x29\x06\xD1", 8) &&
		!memcmp(p+0x1786D0, "\x08\x16\x00\x03\x18\x18\x00\x03", 8) &&
		!memcmp(p+0x1786F0, "\xE0\x11\x00\x03\x08\x16\x00\x03", 8)) return Driver::Alpha;
	// Both Brownie Brown versions walk 56-byte tracks. Verify the
	// command queue and the separate interrupt/output layout as well.
	if(remaining < 0xE00 || offset < 0x41C || p[0] != 0xF0 ||
		memcmp(p+12, "\x00\x20\xD1\xE5\x01\x00\x12\xE3\x14\x00\x00\x0A", 12)) return Driver::Standard;
	if(!memcmp(p, "\xF0\x01\x2D\xE9\x00\x70\xA0\xE3\xFC\x1A\x9F\xE5", 12) &&
		!memcmp(p-0x41C, "\xD0\x1E\x9F\xE5\x00\x20\xD1\xE5", 8) &&
		!memcmp(p-0x2F0, "\x10\x00\x2D\xE9\x02\x0C\xA0\xE3", 8) &&
		!memcmp(p-0x178, "\x10\x00\x2D\xE9\x01\x0B\xA0\xE3", 8) &&
		!memcmp(p+0xADC, "\xF0\x0E\x00\x02\x90\x11\x00\x02", 8)) return Driver::Vacation;
	if(!memcmp(p, "\xF0\x00\x2D\xE9\x00\x70\xA0\xE3\xFC\x1D\x9F\xE5", 12) &&
		!memcmp(p-0x214, "\xC0\x1F\x9F\xE5\x00\x20\xD1\xE5", 8) &&
		!memcmp(p+0xDE4, "\xCC\x2A\x00\x03\xDC\x2D\x00\x03", 8) &&
		!memcmp(p+0xDF8, "\x6C\x2E\x00\x03\x7C\x2E\x00\x03", 8)) return Driver::Mana;
	return Driver::Standard;
}

uint32_t GbaTurboAudio::CommandAddress() const
{
	if(_driver == Driver::Alpha) return _base + 0x179A94;
	return _base - (_driver == Driver::Mana ? 0x214 : 0x41C);
}

bool GbaTurboAudio::ReadyCustom()
{
	auto& d = _live._dmaController->GetState();
	auto& t = _live._timer->GetState().Timer[0];
	if(_driver == Driver::Alpha) {
		_length = 528;
		_counter = 0x030011E0;
		if(!t.Enabled || t.PrescaleMask || 65536-t.ReloadValue != 1064 || Word(InfoPtr,true) != 0x02000480) return false;
		for(unsigned i = 0; i < 2; i++) {
			auto& ch = d.Ch[i+1];
			_buffer[i] = 0x03001608 + i*_length;
			if(!ch.Enabled || ch.Trigger != GbaDmaTrigger::Special || ch.Source != _buffer[i] ||
				ch.Destination != 0x040000A0 + i*4) return false;
		}
		return *Ram(_counter+2,true) < 2 && Routed(0) && Routed(1);
	}
	// These sequencers run once per VBlank, but their mixers run
	// asynchronously. Compare the track state on return from VBlank.
	bool mana = _driver == Driver::Mana;
	_buffer[0] = mana ? 0x03002ACC : 0x02000EF0;
	_buffer[1] = 0;
	_counter = mana ? 0x03002DF0 : 0x020011D0;
	_length = 56 * (mana ? 13 : 12);
	if(mana && (Word(0x03003150,true) != 0xE92D01F0 || Word(0x03003154,true) != 0xE3A00C06 ||
		d.Ch[1].Source != 0x03002E6C || d.Ch[2].Source != 0x03002E7C)) return false;
	return _live._apu->_state.ApuEnabled;
}

void GbaTurboAudio::CopyCustom()
{
	for(unsigned i = 0; i < 2; i++) {
		auto& t = _live._timer->GetState().Timer[i];
		auto& ch = _live._dmaController->GetState().Ch[i+1];
		_timers[i] = {65536u-t.ReloadValue, _apu._privateClock + 65536 - t.Timer, t.Enabled, ch.Enabled};
	}
	_irqMask = 0x600;
}

bool GbaTurboAudio::FinishBrownieFrame()
{
	// A completed scene fade can stop VBlank dispatch and start a new
	// song before the slower copy has finished fading the previous one.
	// Rejoin once at that boundary so the late stop cannot kill the song.
	if((Word(_counter) >> 16) && Word(_counter, true) == 0xFF) Copy();
	if(_tick) return true;
	// A scene load with both sets of tracks stopped is intentional silence.
	for(unsigned offset = 0; offset < _length; offset += 56) {
		if((*Ram(_info+offset, true) | *Ram(_info+offset)) & 1) return false;
	}
	return true;
}

void GbaTurboAudio::Command(const GbaCpuState& cpu)
{
	// The Mana fade-in routine tail-calls the queue writer. Ignore
	// its second visit when replaying the complete fade-in command.
	if(_driver == Driver::Mana && cpu.Pipeline.Execute.Address == _alternate &&
		_lastFadeReturn == cpu.R[14]) {
		_lastFadeReturn = 0;
		return;
	}
	if(_driver == Driver::Mana && cpu.Pipeline.Execute.Address == _alternate+32) _lastFadeReturn = cpu.R[14];
	if(++_calls > 64) _invalid = true;
	if(!_invalid) Run(cpu);
}

void GbaTurboAudio::TickCustom(const GbaCpuState& cpu)
{
	if(_driver == Driver::Alpha) {
		// VBlank releases one half of the DMA buffer. The sequencer
		// fills the opposite half using the driver's own ARM mixer.
		auto flags = Ram(_counter);
		if(_first) memcpy(flags, Ram(_counter,true), 3);
		else {
			if(flags[2] > 1) { _invalid = true; return; }
			flags[2] ^= 1;
			flags[flags[2]] = 0;
		}
		_first = false;
	}
	Run(cpu);
}

void GbaTurboAudio::CustomWrite(uint32_t addr, uint32_t value)
{
	// Only IRQ acknowledgement, mask, audio DMA and timers are
	// needed. Never forward a private write to the live system bus.
	if(addr == 0x04000200) _irqMask = value;
	else if(addr == 0x04000202) return;
	else if(addr == 0x040000C6 || addr == 0x040000D2) _timers[addr == 0x040000D2].Dma = value & 0x8000;
	else if(_driver == Driver::Mana && (addr == 0x040000BC || addr == 0x040000C8 ||
		addr == 0x040000C0 || addr == 0x040000CC)) {
		unsigned i = addr >= 0x040000C8;
		uint32_t expected = addr == 0x040000C0 + i*12 ? 0x040000A0+i*4 : 0x03002E6C+i*16;
		if(value != expected) _invalid = true;
	}
	else if(addr >= 0x04000100 && addr < 0x04000108) {
		auto& t = _timers[(addr-0x04000100)/4];
		if(addr & 2) {
			bool enable = value & 0x80;
			if(enable && (value & 7)) _invalid = true;
			if(enable && !t.Enabled) t.Next = _apu._privateClock + t.Period + 2;
			t.Enabled = enable;
		} else t.Period = 65536u - (value & 65535);
	} else _invalid = true;
}

void GbaTurboAudio::Refill(uint32_t pc)
{
	// Dispatch an ARM interrupt handler on a private stack.
	GbaCpuState cpu = {};
	cpu.CPSR.Mode = GbaCpuMode::Irq;
	cpu.R[13] = 0x03007FA0;
	cpu.R[14] = 0x03007F00;
	cpu.R[15] = pc+8;
	cpu.Pipeline.Mode = GbaAccessMode::Word | GbaAccessMode::Prefetch | GbaAccessMode::NoRotate;
	auto fetch = [&](auto& slot, uint32_t addr) {
		slot.Address = addr;
		slot.OpCode = PrivateRead(GbaAccessMode::Word, addr, true);
	};
	fetch(cpu.Pipeline.Execute, pc);
	fetch(cpu.Pipeline.Decode, pc+4);
	fetch(cpu.Pipeline.Fetch, pc+8);
	Run(cpu);
}

void GbaTurboAudio::AdvanceCustom(uint64_t until)
{
	// Vacation feeds two independently pitched FIFOs from IRQs.
	// Mana transfers a stereo block, then mixes the following block
	// in one shared IRQ. Timer 0 clocks both channels in that case.
	bool mana = _driver == Driver::Mana;
	while(!_invalid) {
		uint64_t next = until+1;
		for(unsigned i = 0; i < (mana ? 1u : 2u); i++) {
			if(_timers[i].Enabled) {
				if(_timers[i].Period < 32) { _invalid = true; return; }
				next = std::min(next, _timers[i].Next);
			}
		}
		if(next > until) break;
		_apu._privateClock = next;
		_apu.Run();
		bool refill = false;
		for(unsigned i = 0; i < 2; i++) {
			auto& timer = _timers[mana ? 0 : i];
			if(!timer.Enabled || timer.Next != next) continue;
			auto& fifo = _apu._fifo[i];
			bool low = fifo.Size() <= 3 && _timers[i].Dma;
			if(!fifo.Empty()) (i ? _apu._state.DmaSampleB : _apu._state.DmaSampleA) = int8_t(fifo.Pop());
			if(low) {
				if(mana) {
					for(unsigned j = 0; j < 16; j++) fifo.Push(*Ram(0x03002E6C+i*16+j),j&3,(j&3)==3);
					refill = true;
				} else Refill(_base - (i ? 0x178 : 0x2F0));
			}
			if(!mana || i == 1) timer.Next += timer.Period;
		}
		if(refill) Refill(0x03003150);
	}
	_apu._privateClock = until;
	_apu.Run();
}
