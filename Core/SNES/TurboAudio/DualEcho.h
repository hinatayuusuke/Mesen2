#pragma once
#include "Driver.h"

namespace SnesAudio
{
class DualEcho final : public Driver
{
	static bool DualEchoReady(const SpcState& state)
	{
		return !state.RomEnabled && !state.OutputReg[0] && !state.OutputReg[1] &&
			state.OutputReg[2] == 0xDD && state.OutputReg[3] == 0xEE;
	}

public:
	static constexpr const char* Profile = "DualEcho Ports01 LoadF0 ReadyDDEE";
	DualEcho() : Driver(Protocol::DualEcho) {}

	static bool Detect(const Signal& input)
	{
		const auto& state = input.State;
		if(state.RomEnabled) return false;
		bool ready = !input.Port && DualEchoReady(state) && (input.Value == 0xF0 || !input.Value);
		bool repeat = input.Port == 1 && !input.Value && state.NewCpuRegs[1] &&
			state.OutputReg[1] == state.NewCpuRegs[1] && state.OutputReg[0] == state.OutputReg[1] &&
			!state.NewCpuRegs[0] && state.OutputReg[3] == 1;
		return ready || repeat;
	}

	bool Evidence() const override { return _echoes && Driver::Evidence(); }

	void Send(SpcState& s, Command& cmd) override
	{
		// A released port retains the previous reply. Invalidate a stale
		// match on the isolated SPC only.
		if(cmd.Id && s.OutputReg[cmd.Port] == cmd.Id) s.OutputReg[cmd.Port] = 0;
		Driver::Send(s, cmd);
	}

	bool Acknowledged(SpcState& s, const Command& cmd) override
	{
		return !cmd.Id || s.OutputReg[cmd.Port] == cmd.Id;
	}

	void Write(const Signal& input) override
	{
		const auto& state = input.State;
		const uint8_t port = input.Port, value = input.Value;
		if(!port && !value && DualEchoReady(state)) _sawTransfer = true;
		if(state.RomEnabled) return;
		// The resident loader uses IPL-style byte counters. F0 can occur
		// within the stream too. Only a zero written after DD EE returns
		// control to the sound driver; another F0 starts the next block.
		// A state restored mid-block can miss the initial F0 entirely.
		bool loading = state.OutputReg[1] == 0xBB && state.OutputReg[0] == state.NewCpuRegs[0];
		if(!_upload && !port && (value == 0xF0 || loading)) {
			_upload = true;
			_uploadStart = state.Cycle;
			_written = 0;
		}
		if(_upload) {
			MarkWrite(state);
			// Metal Max Returns may issue a sound on port 1 before the
			// loader has replaced its BB reply with zero.
			bool handoff = state.NewCpuRegs[0] == 0xFF && state.OutputReg[1] == 0xBB &&
				state.OutputReg[2] == 0xDD && state.OutputReg[3] == 0xEE;
			if(!port && !value && (DualEchoReady(state) || handoff)) {
				_upload = false;
				Synchronize = true;
				_sawTransfer = true;
			}
			return;
		}

		// The game writes zero to idle ports every frame and can repeat a
		// strobe until acknowledged. Neither changes the hardware latch or
		// interrupts an otherwise valid PCM comparison.
		const auto* in = state.NewCpuRegs;
		if(value == in[port]) return;
		MarkWrite(state);
		if(port >= 2) {
			_written |= 1 << port;
			return;
		}
		if(in[port] && in[port] == state.OutputReg[port] && _echoes < 2) ++_echoes;
		Queue({ value, { 0, in[2], in[3] }, false, port, _written });
		_written = 0;
	}
};
}
