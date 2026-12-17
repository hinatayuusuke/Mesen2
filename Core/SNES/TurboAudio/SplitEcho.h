#pragma once
#include "Driver.h"

namespace SnesAudio
{
class SplitEcho final : public Driver
{
	static bool SplitReady(const SpcState& state)
	{
		const auto* in = state.NewCpuRegs;
		const auto* out = state.OutputReg;
		return !state.RomEnabled && in[0] <= 1 && in[0] == out[0] && in[1] == out[1] &&
			!out[2] && (out[3] & 0x20) && in[3] == out[3];
	}

public:
	static constexpr const char* Profile = "SplitEcho Music0 Effect1 Load3 Ready20";
	SplitEcho() : Driver(Protocol::SplitEcho) {}

	static bool Detect(const Signal& input)
	{
		const auto& state = input.State;
		if(state.RomEnabled) return false;
		const uint8_t port = input.Port, value = input.Value;
		// Sample the CC header, not the last 80 retry, which can precede
		// the AA BB response. A state load may instead start mid-stream.
		const auto* in = state.NewCpuRegs;
		const auto* out = state.OutputReg;
		bool loader = !port && out[1] == 0xBB && !out[2] && out[3] == 0x20 &&
			!in[2] && in[3] == 0x22 && ((value == 0xCC && out[0] == 0xAA && in[1] == 1) ||
				(out[0] == in[0] && value == uint8_t(out[0] + 1)));
		bool effect = port == 1 && value && value < 0x50 && value != in[1] &&
			in[0] == 1 && !in[2] && in[3] == 0x20 && SplitReady(state);
		return loader || effect;
	}

	bool Boundary(const SpcState& s) const override { return SplitReady(s); }

	bool Idle(const SpcState& s, const Command& cmd) const override
	{
		return s.OutputReg[cmd.Port] == s.NewCpuRegs[cmd.Port];
	}

	void Write(const Signal& input) override
	{
		const auto& state = input.State;
		const uint8_t port = input.Port, value = input.Value;
		if(state.RomEnabled) return;
		const auto* in = state.NewCpuRegs;
		const auto* out = state.OutputReg;

		// Kyuuyaku Megami Tensei requests the resident IPL-style loader
		// on port 3. The byte counter on port 0 wraps through zero, and
		// port 1 carries data rather than effects until the final header.
		// A restored state may already be streaming bytes to $2200.
		bool loader = out[1] == 0xBB && !out[2] && out[3] == 0x20 && in[2] == 0 && in[3] == 0x22;
		if(!_upload && ((port == 3 && value == 0x80) || loader)) {
			_upload = true;
			_uploadStart = state.Cycle;
			_written = _echoPending = _dataWords = 0;
		}
		if(_upload) {
			MarkWrite(state);
			if(port) {
				_written |= 1 << port;
				return;
			}
			if(out[1] == 0xBB && out[0] == in[0]) {
				if(_written == 2 && value == uint8_t(out[0] + 1) && _dataWords < 16) ++_dataWords;
				uint8_t end = uint8_t(out[0] + 4);
				if(_written == 0x0E && !in[1] && !in[2] && in[3] == 7 && value == (end ? end : 4)) {
					_sawTransfer |= _dataWords >= 16;
					_upload = false;
					Synchronize = true;
				}
			}
			_written = 0;
			return;
		}

		// Start/stop is latched on port 0. Retried writes of 01 are not
		// additional starts. Repeated cursor sounds alternate IDs on port 1.
		if(in[port] == value) return;
		MarkWrite(state);
		if(port == 1) _echoPending |= 2;
		Queue({ value, {}, false, port });
	}
};
}
