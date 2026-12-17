#pragma once
#include "Driver.h"

namespace SnesAudio
{
// Both Shin Megami Tensei drivers clear input latches themselves.
// I rotates the sound port. II uses port 0 only. Neither uses the
// independent effect echo of Kyuuyaku Megami Tensei.
class AutoClear : public Driver
{
protected:
	using Driver::Driver;

	void Begin(const SpcState& s)
	{
		if(!_upload) {
			_uploadStart = s.Cycle;
			_dataWords = 0;
			_upload = true;
		}
	}

	void Finish()
	{
		_upload = false;
		_sawTransfer |= _dataWords >= 16;
		Synchronize = true;
	}

	// An empty latch is not enough. The SPC polls the ports, clears
	// them as a group and then increments its counter. Sending between
	// the poll and the clear silently drops the effect. Wait for the
	// playback SPC's next counter change, independent of the live one.
	bool Idle(const SpcState& s, const Command& cmd) const override
	{
		return s.OutputReg[0] != _initialReply && !s.NewCpuRegs[cmd.Port];
	}

	bool Acknowledged(SpcState& s, const Command& cmd) override { return !s.NewCpuRegs[cmd.Port]; }
};

class RotatingClear final : public AutoClear
{
	bool _end = false;
public:
	static constexpr const char* Profile = "RotatingClear Counter16 Effects0123";
	RotatingClear() : AutoClear(Protocol::RotatingClear) {}

	static bool Detect(const Signal& input)
	{
		const auto& s = input.State;
		// Payload words from StreamReply can transiently show EE as
		// their reply counter. A length header has no port-2/3 payload.
		return !s.RomEnabled && !input.Port && !(input.Mask & 12) && s.OutputReg[1] == 0xEE &&
			!s.OutputReg[2] && !s.OutputReg[3] && !s.NewCpuRegs[0] &&
			!s.NewCpuRegs[1] && !s.NewCpuRegs[2] && !s.NewCpuRegs[3];
	}

	void Write(const Signal& input) override
	{
		const auto& s = input.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		auto port = input.Port, value = input.Value;
		if(Detect(input) || (!port && value == 0xFE && !_upload)) {
			Begin(s);
			return;
		}
		if(!_upload) {
			if(value) Queue({value, {}, false, port});
			return;
		}

		// Data consists of a payload on 2/3 and a 16-bit index on 0/1.
		// FFFF continues the upload. Only a standalone 0000 ends it.
		if(_end) {
			if(port != 1 || value) Invalid = true;
			else Finish();
			_end = false;
		} else if(!port) {
			if(input.Mask == 2 && !value) {
				_end = true;
			} else if(input.Mask == 14 && value == s.OutputReg[0] && _dataWords < 16) {
				++_dataWords;
			}
		}
	}
};

class AlternatingClear final : public AutoClear
{
public:
	static constexpr const char* Profile = "AlternatingClear Tokens12 Ready789A";
	AlternatingClear() : AutoClear(Protocol::AlternatingClear) {}

	static bool Detect(const Signal& input)
	{
		const auto& s = input.State;
		const auto* out = s.OutputReg;
		return !s.RomEnabled && !input.Port && input.Mask == 12 && (input.Value == 1 || input.Value == 2) &&
			!out[0] && out[1] == 0xEE && (out[2] == 0x78 || out[2] == 0xFF) && !s.NewCpuRegs[0];
	}

	void Write(const Signal& input) override
	{
		const auto& s = input.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		if(input.Port) return;
		uint8_t value = input.Value;
		if(Detect(input) || (!input.Mask && value == 0xFE)) {
			Begin(s);
			return;
		}
		if(_upload) {
			if(input.Mask == 12 && (value == 1 || value == 2)) {
				// During data transfer the reply is the previous token.
				// The last zero pair need not alternate its reply.
				if(_dataWords < 16) {
					if(s.OutputReg[0] + value == 3) ++_dataWords;
					else _dataWords = 0;
				}
				return;
			}
			// The final two zero words are followed by the first normal
			// command. Require the SPC's ready signature before resuming.
			if(input.Mask || s.OutputReg[2] != 0x78 || s.OutputReg[3] != 0x9A) {
				Invalid = true;
				return;
			}
			Finish();
		}
		if(value) Queue({value});
	}
};
}
