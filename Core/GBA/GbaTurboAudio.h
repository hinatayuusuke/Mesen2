#pragma once
#ifdef LIBRETRO
#include "GBA/Debugger/DummyGbaCpu.h"
#include "GBA/APU/GbaApu.h"

// The audio drivers are game code. Only the playback copy runs at host time. Never feed
// its memory, status flags or audio completion times back to the game.
class GbaTurboAudio final : private DummyGbaCpu
{
	GbaConsole& _live;
	GbaApu _apu;
	uint8_t _ewram[0x40000], _iwram[0x8000];
	string _hash, _generation;
	uint32_t _base = 0, _alternate = 0, _info = 0, _return = 0;
	// Regions checked during analysis: active PCM rings or sequencer tracks.
	uint32_t _buffer[2] = {}, _counter = 0;
	uint32_t _dma[2] = {};
	uint32_t _source[2] = {}, _period = 0, _length = 0;
	uint64_t _nextSample = 0, _target = 0, _start = 0;
	unsigned _budget = 0, _routineBudget = 0, _matches = 0, _missed = 0, _calls = 0, _wait = 0;
	bool _changed[2] = {};
	bool _analyze = false, _verified = false, _playing = false, _invalid = false;
	bool _fusion = false;
	enum class Driver { Standard, Vacation, Mana, Alpha };
	Driver _driver = Driver::Standard;
	struct SoundTimer {
		uint32_t Period = 0;
		uint64_t Next = 0;
		bool Enabled = false;
		bool Dma = false;
	} _timers[2];
	uint16_t _irqMask = 0;
	uint32_t _lastFadeReturn = 0;
	bool Brownie() const { return _driver == Driver::Vacation || _driver == Driver::Mana; }
	uint32_t CommandAddress() const;
	Driver DetectDriver(uint32_t pc) const;
	bool ReadyCustom();
	void CopyCustom();
	bool FinishBrownieFrame();
	void AdvanceCustom(uint64_t until);
	void Refill(uint32_t pc);
	void CustomWrite(uint32_t addr, uint32_t value);
	void Command(const GbaCpuState& cpu);
	void TickCustom(const GbaCpuState& cpu);
	bool PlaybackValid();
	bool _first = false, _tick = false, _scanned = false;

	uint8_t* Ram(uint32_t addr, bool live = false);
	uint32_t Word(uint32_t addr, bool live = false);
	uint32_t PrivateRead(GbaAccessModeVal mode, uint32_t addr, bool code) override;
	void PrivateWrite(GbaAccessModeVal mode, uint32_t addr, uint32_t value) override;
	bool Run(const GbaCpuState& cpu);
	void Copy();
	void Advance(uint64_t until);
	void Stop();
	bool Signature(uint32_t pc, bool alternate) const;
	void Scan();
	bool Ready();
	bool ReadyFusion();
	bool FusionSignature(uint32_t pc) const;
	bool FusionCommand(uint32_t pc, uint32_t caller) const;
	uint32_t SoundInfo();
	bool HasPostMix() const;
	bool Routed(unsigned fifo) const;
	void Enter(const GbaCpuState& cpu);
	void Verify();
	string Profile() const;

public:
	explicit GbaTurboAudio(GbaConsole& live);
	~GbaTurboAudio();
	void Begin(unsigned speed, bool analyze, bool playback);
	bool Watching() const { return _base && (_playing || (_analyze && !_verified)); }
	bool Playing() const { return _playing; }
	void EndFrame();

	__forceinline void Observe(const GbaCpuState& cpu)
	{
		uint32_t pc = cpu.Pipeline.Execute.Address;
		if(_return && pc == _return) Verify();
		if(_driver != Driver::Standard) {
			if(pc == _base && cpu.CPSR.Thumb == (_driver == Driver::Alpha)) Enter(cpu);
			else if(_playing) {
				if(_driver == Driver::Alpha) {
					if(cpu.CPSR.Thumb && pc - _alternate <= 0xBC && (cpu.Pipeline.Execute.OpCode & 0xFF00) == 0xB500) Command(cpu);
				} else if(!cpu.CPSR.Thumb && (pc == _alternate || pc == _alternate+32 ||
					(_driver == Driver::Mana && pc == _alternate+216))) Command(cpu);
			}
			return;
		}
		if(!cpu.CPSR.Thumb) return;
		if(_fusion) {
			if(pc == _base) Enter(cpu);
			else if(_playing && (cpu.Pipeline.Execute.OpCode & 0xFF00) == 0xB500 &&
				FusionCommand(pc, cpu.R[14])) Enter(cpu);
			return;
		}
		if(pc == _base || (_alternate && pc == _alternate) ||
			(_playing && pc - _base < 0x2200 && pc - _base >= 0xC00 &&
			 (cpu.Pipeline.Execute.OpCode & 0xFF00) == 0xB500)) {
			Enter(cpu);
		}
	}
};
#endif
