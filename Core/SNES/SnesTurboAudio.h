#pragma once
#include "pch.h"
#include <array>
#include <deque>

class Spc;
class Dsp;
class IkumSequencer;

// For resident SPC drivers with acknowledged command ports. The
// emulated CPU always talks to the live SPC, including during uploads.
class SnesTurboAudio final
{
public:
	SnesTurboAudio(Spc& live, string hash);
	~SnesTurboAudio();
	void Configure(unsigned speed, bool analyze, bool playback);
	void Write(uint8_t port, uint8_t value);
	Dsp* FinishBuffer();
	bool Active() const { return _active; }

private:
	struct Command
	{
		uint8_t Id = 0;
		std::array<uint8_t, 3> Args = {};
		bool ClearArgument = false;
		uint8_t Port = 0;
		uint8_t ArgumentMask = 0;
	};
	enum class Protocol { Echo, Echo7, Chun, InvertedEcho, Counter8, DualEcho, ToggleEcho, Ikum, SplitEcho };
	enum class Phase { Ready, WaitIdle, Acknowledge, Release };

	Spc& _live;
	unique_ptr<Spc> _player;
	unique_ptr<IkumSequencer> _ikum;
	string _hash;
	string _generation;
	Protocol _protocol = Protocol::Echo;
	bool _verified = false;
	bool _awaitLength = false;
	bool _awaitAck = false;
	unsigned _triples = 0;
	bool _analyze = false;
	bool _active = false;
	bool _upload = false;
	bool _synchronize = false;
	bool _unsupported = false;
	// A command may straddle frames. Bound both stalled handshakes and
	// data streams that never reach a recognized terminator.
	uint64_t _lastWrite = 0;
	uint64_t _uploadStart = 0;
	bool _wrote = false;
	unsigned _speed = 100;
	unsigned _matchedSamples = 0;
	unsigned _echoes = 0;
	unsigned _dataWords = 0;
	bool _sawTransfer = false;
	uint8_t _written = 0;
	uint8_t _token = 0;
	uint8_t _echoPending = 0;
	Command _pending;
	std::deque<Command> _commands;
	Phase _phase = Phase::Ready;
	uint64_t _phaseStart = 0;
	uint64_t _liveCycle = 0;
	uint64_t _target = 0;
	unsigned _fraction = 0;

	string Profile(Protocol protocol) const;
	bool DriverReady() const;
	void WriteIkum(uint8_t port, uint8_t value);
	void WriteCounter8(uint8_t mask, uint8_t value);
	void WriteEcho7(uint8_t mask, uint8_t value);
	void WriteSplitEcho(uint8_t port, uint8_t value);
	void WriteToggleEcho(uint8_t port, uint8_t value);
	void WriteDualEcho(uint8_t port, uint8_t value);
	void WriteInverted(uint8_t port, uint8_t value);
	void WriteChun(uint8_t mask, uint8_t value);
	void Queue(const Command& command);
	void Snapshot();
	void Stop();
	void Verify();
	bool Advance(uint64_t target);
};
