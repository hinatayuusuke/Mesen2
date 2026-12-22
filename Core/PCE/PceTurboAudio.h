#pragma once
#ifdef LIBRETRO
#include "PCE/Debugger/DummyPceCpu.h"
#include "PCE/PcePsg.h"
#include "PCE/PceCdAudioProfiles.h"

class PceConsole;

// The live CPU owns all game-visible state. The playback CPU sees ROM,
// a private copy of work RAM and only the sound-related I/O registers.
class PceTurboAudio final
{
	static constexpr uint32_t Timer = 1 << 24;
	struct Entry { uint32_t Key; uint8_t Sp; };
	struct Event { uint32_t Clock; uint8_t Reg, Value; };
	PceConsole& _console;
	PceMemoryManager& _memory;
	DummyPceCpu _cpu;
	PcePsg _psg;
	uint8_t _ram[0x2000] = {};
	// CD overlays may keep their driver, score and cursors in writable
	// banks. Never reuse a cached HuCard address for these programs.
	bool _cd = false;
	unique_ptr<PceCdAudioProfiles> _profiles;
	PceCdAudioProfiles::Driver _driver;
	bool _checking = false, _skipCache = false, _seen = false;
	unsigned _absent = 0;
	uint8_t _remapped = 0;
	uint32_t Companion(uint32_t key) const;
	void ResetDriver();
	void CheckSaved(uint32_t key);
	void InvalidateCode();
	vector<uint8_t> _overlay;
	void SnapshotRam();
	uint8_t* OverlayByte(uint8_t bank, uint16_t offset);
	PceMemoryManagerState _bus = {};
	vector<Entry> _stack;
	vector<uint32_t> _common;
	vector<Event> _events;
	string _hash, _generation;
	uint32_t _key = 0, _timerWorker = 0;
	unsigned _ddaDepth = 0, _ddaDelay = 0;
	uint64_t _ddaTick = 0;
	unsigned _samples = 0, _matches = 0, _index = 0, _depth = 0, _missed = 0;
	unsigned _cycles = 0, _budget = 0, _wait = 0;
	uint64_t _origin = 0, _start = 0, _nextIrq = 0;
	uint8_t _reload = 0;
	bool _verified = false, _playing = false, _invalid = false;
	bool _analyze = false, _first = false, _tick = false, _heard = false;
	void Discover();
	void Verify();
	void Execute(const PceCpuState& state, bool dda = false);
	bool HasDdaWorker() const;
	bool HasSampleWorker() const;
	bool SampleBiosCall(uint16_t target);
	void Render(uint64_t at, bool timed = false);
	bool TimerReady() const;
	void Stop();
	string Profile() const;
public:
	explicit PceTurboAudio(PceConsole& console);
	~PceTurboAudio();
	bool Playing() const { return _playing; }
	void Begin(unsigned speed, bool analyze, bool playback);
	void EndFrame();
	void RunTimer(uint64_t end);
	void Call(const PceCpuState& state, uint16_t vector);
	void Return(uint8_t sp);
	void ObserveWrite(uint16_t addr, uint8_t value);

	void Cycle() { _cycles += _bus.FastCpuSpeed ? 3 : 12; }
	void SetSpeed(bool slow) { _bus.FastCpuSpeed = !slow; }
	uint8_t Read(uint16_t addr, MemoryOperationType type);
	void Write(uint16_t addr, uint8_t value);
	uint8_t ReadMpr(uint8_t mask);
	void WriteMpr(uint8_t mask, uint8_t value);
};
#endif
