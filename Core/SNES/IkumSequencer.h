#pragma once
#include <deque>
#include "SNES/Debugger/DummySnesCpu.h"
#include "SNES/SnesConsole.h"
#include "SNES/SnesMemoryManager.h"
#include "SNES/SpcTypes.h"

// IKUM0507 (FEDA) decodes the score on the 65816 every video frame.
// Run just its music and effect tracks and packet encoder on a private
// bus. No game instruction, stack write or port read reaches the live bus.
class IkumSequencer final : public DummySnesCpu
{
	struct Packet
	{
		uint64_t At;
		uint8_t Id;
		uint8_t Mask;
		uint8_t Args[3];
	};
	const uint8_t* _rom;
	uint32_t _size;
	uint8_t _ram[0x10000];
	uint8_t _ports[4] = {};
	uint8_t _mask = 0;
	bool _invalid = false;
	bool _effect = false;
	uint8_t _volume = 0;
	// Carry the fractional SPC clock forward, including across speed changes.
	const double _period;
	double _next = 0;
	uint64_t _time = 0;
	std::deque<Packet> _packets;

	// Use bus accesses to space the writes within a tick. The playback
	// SPC supplies the real acknowledgement for every packet.
	uint8_t Read(uint32_t addr, MemoryOperationType) override
	{
		++_time;
		if(addr >= 0xC00000 && addr - 0xC00000 < _size) return _rom[addr - 0xC00000];
		if(addr < 0x2000 || (addr >> 16) == 0x7E) return _ram[addr & 0xFFFF];
		// The encoder waits for the previous strobe. The actual SPC
		// handshake is performed when the packets are played.
		if(addr == 0x2140) return _ports[0];
		_invalid = true;
		return 0;
	}

	void Write(uint32_t addr, uint8_t value, MemoryOperationType) override
	{
		++_time;
		if(addr < 0x2000 || (addr >> 16) == 0x7E) {
			_ram[addr & 0xFFFF] = value;
		} else if(addr >= 0x2140 && addr <= 0x2143) {
			unsigned port = addr & 3;
			_ports[port] = value;
			if(port) {
				_mask |= 1 << port;
			} else {
				_packets.push_back({ _time, value, _mask, { _ports[1], _ports[2], _ports[3] } });
				_mask = 0;
				if(_packets.size() > 128) _invalid = true;
			}
		} else {
			_invalid = true;
		}
	}

	void Send(uint8_t id, uint8_t arg, bool parameter)
	{
		if(parameter) Write(0x2141, arg, MemoryOperationType::Write);
		_ram[0x1F0F] = ((_ports[0] ^ 0x80) & 0x80) | id;
		Write(0x2140, _ram[0x1F0F], MemoryOperationType::Write);
	}

	bool Tick(uint64_t at)
	{
		_time = at;
		if(_effect) {
			for(unsigned i = 0; i < _ram[0x1F25]; ++i) Send(3, 8 + i, true);
			Send(7, 0, false);
			_effect = false;
		}
		Send(5, _volume, true);
		SnesCpuState cpu = {};
		cpu.K = cpu.DBR = 0xC5;
		cpu.PC = 0x05B9;
		cpu.SP = 0x1EFF;
		cpu.D = 0x1F00;
		cpu.PS = 0x34;
		SetDummyState(cpu);
		// Stop before the caller's RTS. Bound malformed/unexpected code.
		for(unsigned i = 0; i < 16000 && !_invalid; ++i) {
			const auto& s = GetState();
			if(s.K != 0xC5 || s.PC >= 0x1000 || s.StopState != SnesCpuStopState::Running) return false;
			if(s.PC == 0x05BF && s.SP == cpu.SP) return (_ports[0] & 0x7F) == 2;
			Exec();
		}
		return false;
	}

public:
	IkumSequencer(SnesConsole* console, double clockRatio) :
		DummySnesCpu(console, CpuType::Snes), _period((1364 * 262 - 2) * clockRatio)
	{
		auto* cart = console->GetCartridge();
		_rom = cart->DebugGetPrgRom();
		_size = cart->DebugGetPrgRomSize();
		memcpy(_ram, console->GetMemoryManager()->DebugGetWorkRam(), sizeof(_ram));
		_ports[0] = _ram[0x1F0F];
		_volume = _ram[0x1F19];
	}

	void Effect(const uint8_t* ram)
	{
		if(ram[0x1F25] > 4) {
			_invalid = true;
			return;
		}
		// Slot 1 (channels 8+) is restarted independently of the music.
		// Slot 0 and its decompression windows must retain their position.
		memcpy(_ram + 0x1FAA, ram + 0x1FAA, 0x46);
		_ram[0x1F25] = ram[0x1F25];
		_ram[0x1F1C] |= 2;
		_effect = true;
	}

	void Volume(uint8_t value, uint64_t at)
	{
		_volume = value;
		if(!_next) _next = double(at);
	}

	// During learning, require the isolated sequencer to predict every
	// strobe and its argument bytes, including packed note data.
	bool Match(uint8_t value, uint8_t mask, const uint8_t* in)
	{
		if(_packets.empty()) {
			if((value & 0x7F) != 5) return false;
			_volume = in[1];
			if(!Tick(0) || _packets.empty()) return false;
		}
		const Packet& p = _packets.front();
		if(p.Id != value || p.Mask != mask) return false;
		for(int i = 1; i < 4; ++i) {
			if((mask & (1 << i)) && p.Args[i-1] != in[i]) return false;
		}
		_packets.pop_front();
		return true;
	}

	template<class Run>
	bool Advance(SpcState& state, uint64_t target, Run run)
	{
		// One NTSC frame at the SPC half-cycle clock, irrespective of
		// how many video frames the frontend emulates per call.
		while(_next && _next < target) {
			if(!Tick(uint64_t(_next))) return false;
			_next += _period;
		}
		while(!_packets.empty() && state.Cycle < target) {
			const Packet& p = _packets.front();
			if(p.At >= target) break;
			if(p.At > state.Cycle) run(p.At);
			// Starting the title song can occupy the SPC for several frames.
			// Keep the queue bounded even if the receiver stops answering.
			if(state.StopState != SnesCpuStopState::Running || state.Cycle > p.At + 10 * _period) return false;
			if(state.OutputReg[0] != state.NewCpuRegs[0]) {
				run(std::min(target, state.Cycle + 8));
				continue;
			}
			for(int i = 1; i <= 3; ++i) {
				if(p.Mask & (1 << i)) state.CpuRegs[i] = state.NewCpuRegs[i] = p.Args[i-1];
			}
			state.CpuRegs[0] = state.NewCpuRegs[0] = p.Id;
			_packets.pop_front();
		}
		run(target);
		return state.StopState == SnesCpuStopState::Running;
	}
};
