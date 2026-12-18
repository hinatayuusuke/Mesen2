#pragma once
#include "SNES/SpcTypes.h"
#include <array>
#include <deque>

namespace SnesAudio
{
enum class Protocol
{
	Echo, Echo7, Chun, InvertedEcho, Counter8, DualEcho, ToggleEcho, Ikum, SplitEcho,
	ByteEcho, EchoE0, PacketCounter, RotatingClear, AlternatingClear, Countdown,
	MusicLatch, FrameEcho, ReplyStrobe, ResidentEcho, TwinStrobe, InverseWord,
	StreamReply,
	StoryEcho, BlockPhase, FourLatch,
	RingPort, PageLoader, Count
};
enum class Phase { Ready, WaitIdle, Acknowledge, Release };

struct Command
{
	uint8_t Id = 0;
	std::array<uint8_t, 3> Args = {};
	bool ClearArgument = false;
	uint8_t Port = 0;
	uint8_t ArgumentMask = 0;
};

// Observations never modify the live SPC. Mask records the ports written
// since the last port-0 strobe, even when checking a different decoder.
struct Signal
{
	const SpcState& State;
	uint8_t Port, Value, Mask;
	bool IkumSender;
};

class Driver
{
protected:
	// Watch the first audible output after each song change. Count
	// playback samples, not fast-forwarded video frames.
	bool _watchSong = false;
	unsigned _silentSamples = 0;
	bool _awaitLength = false;
	bool _awaitAck = false;
	bool _upload = false;
	uint64_t _uploadStart = 0;
	uint64_t _lastWrite = 0;
	uint64_t _syncStart = 0;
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
	uint8_t _initialReply = 0;

	void MarkWrite(const SpcState& state)
	{
		_lastWrite = state.Cycle;
		Wrote = true;
	}

	void Queue(const Command& command)
	{
		if(!Playing || Synchronize) return;
		if(_commands.size() >= QueueLimit()) {
			Overflow();
			return;
		}
		_commands.push_back(command);
	}

	virtual unsigned QueueLimit() const { return 32; }
	virtual void Overflow() { Invalid = true; }

	static void SetPort(SpcState& s, unsigned port, uint8_t value)
	{
		s.NewCpuRegs[port] = s.CpuRegs[port] = value;
	}

	virtual bool Idle(const SpcState&, const Command&) const { return true; }

	virtual void Send(SpcState& s, Command& cmd)
	{
		for(unsigned i = 1; i <= 3; ++i) {
			if(cmd.ArgumentMask & (1 << i)) SetPort(s, i, cmd.Args[i - 1]);
		}
		SetPort(s, cmd.Port, cmd.Id);
	}

	virtual bool Acknowledged(SpcState& s, const Command& cmd)
	{
		return s.OutputReg[cmd.Port] == cmd.Id;
	}

public:
	const Protocol Kind;
	bool Playing = false;
	bool Invalid = false;
	bool Wrote = false;
	bool Synchronize = false;

	explicit Driver(Protocol kind) : Kind(kind) {}
	virtual ~Driver() = default;
	virtual void Write(const Signal& input) = 0;
	virtual bool Ready(const SpcState& s) const { return !s.RomEnabled; }
	virtual bool Boundary(const SpcState&) const { return true; }
	virtual bool CanSync(const SpcState& s) const
	{
		return Boundary(s) && !_upload && !_awaitLength && !_written;
	}
	virtual bool Evidence() const { return _sawTransfer || _echoes >= 2; }
	virtual bool Matched() const { return true; }
	virtual void OnSnapshot() {}
	virtual void EndFrame(const SpcState& s)
	{
		if(!_echoPending || !Boundary(s)) return;
		for(int port = 0; port < 2; ++port) {
			if((_echoPending & (1 << port)) && s.OutputReg[port] == s.NewCpuRegs[port]) {
				_echoPending &= ~(1 << port);
				if(_echoes < 2) ++_echoes;
			}
		}
	}

	bool Busy() const
	{
		return _pending.Id || _written || _upload || _awaitLength || _awaitAck || _echoPending;
	}

	bool TimedOut(uint64_t now, uint64_t commandLimit, uint64_t uploadLimit)
	{
		// A loader terminator is insufficient if the driver never returns
		// to its playback boundary, even with continued port activity.
		if(Playing && Synchronize) {
			if(!_syncStart) _syncStart = now;
			if(now - _syncStart > uploadLimit) return true;
		}
		return (_upload && now - _uploadStart > uploadLimit) ||
			(Busy() && now - _lastWrite > commandLimit);
	}

	bool CanVerify(const SpcState& s) const
	{
		return !Invalid && !Busy() && Evidence() && Ready(s) && Boundary(s);
	}

	void WatchSong()
	{
		_watchSong = true;
		_silentSamples = 0;
	}

	bool CheckSong(const int16_t* native, unsigned nativeCount,
		const int16_t* player, unsigned count, unsigned sampleRate)
	{
		if(!_watchSong || !count) return true;
		auto audible = [](int16_t v) { return v != 0; };
		if(std::any_of(player, player + count, audible)) {
			_watchSong = false;
		} else if(std::any_of(native, native + nativeCount, audible)) {
			_silentSamples += count / 2;
			return _silentSamples < sampleRate / 2;
		} else {
			_silentSamples = 0; // The game itself is silent.
		}
		return true;
	}

	void ClearPlayback()
	{
		_watchSong = false;
		_syncStart = 0;
		_commands.clear();
		_phase = Phase::Ready;
		Playing = false;
	}

	// Keep the strobe latched until this SPC (not the live one) answers.
	// A timeout is terminal for this playback attempt.
	template<class Run>
	bool Advance(SpcState& s, uint64_t target, uint64_t timeout, Run run)
	{
		while(s.Cycle < target && !_commands.empty()) {
			auto& cmd = _commands.front();
			if(_phase == Phase::Ready) {
				_phaseStart = s.Cycle;
				_initialReply = s.OutputReg[0];
				_phase = Phase::WaitIdle;
			}
			if(_phase == Phase::WaitIdle && Idle(s, cmd)) {
				Send(s, cmd);
				_phase = Phase::Acknowledge;
			}
			if(_phase != Phase::WaitIdle && Acknowledged(s, cmd)) {
				_commands.pop_front();
				_phase = Phase::Ready;
				continue;
			}
			if(s.Cycle - _phaseStart > timeout || s.StopState != SnesCpuStopState::Running) return false;
			run(std::min(target, s.Cycle + 16));
		}
		run(target);
		return s.StopState == SnesCpuStopState::Running;
	}
};

// Drivers which submit arguments before a port-0 strobe.
class PortZero : public Driver
{
protected:
	using Driver::Driver;
	virtual void Strobe(const SpcState& state, uint8_t mask, uint8_t value) = 0;
public:
	void Write(const Signal& input) override
	{
		MarkWrite(input.State);
		_written = input.Port ? input.Mask : 0;
		if(!input.Port) Strobe(input.State, input.Mask, input.Value);
	}
};
}
