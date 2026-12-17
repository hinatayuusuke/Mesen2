#pragma once
#include "Driver.h"

namespace SnesAudio
{
// Later Square: unlike Echo7, blocks use E0, two-byte payloads may
// start on port 1, and the receiver reports EE during the transfer.
class EchoE0 final : public PortZero
{
public:
	static constexpr const char* Profile = "EchoE0 Modes237 ReadyEE AutoClear";
	EchoE0() : PortZero(Protocol::EchoE0) {}

	static bool Detect(const Signal& input)
	{
		const auto& s = input.State;
		return !input.Port && !s.RomEnabled && input.Mask == 2 && input.Value == 0xE0 &&
			s.NewCpuRegs[1] == 0xE0 && s.OutputReg[1] == 0xEE &&
			s.OutputReg[0] < 0x80 && s.OutputReg[0] == s.NewCpuRegs[0];
	}

	bool Idle(const SpcState& s, const Command&) const override { return !s.NewCpuRegs[0]; }
	bool Acknowledged(SpcState& s, const Command&) override { return !s.NewCpuRegs[0]; }

	void Strobe(const SpcState& s, uint8_t mask, uint8_t value) override
	{
		if(s.RomEnabled) return;
		const auto* in = s.NewCpuRegs;
		const auto ack = s.OutputReg[0];
		if(Detect({s, 0, value, mask, false})) {
			_upload = false;
			_sawTransfer = Synchronize = true;
			return;
		}
		bool header = mask == 14 && (in[1] == 2 || in[1] == 3 || in[1] == 7) &&
			((value == 0x11 && ack == 0x10) || (value == 0xE0 && ack == in[0]));
		bool block = (mask == 6 || mask == 12 || mask == 14) && ack == in[0] &&
			(s.OutputReg[1] == 0xEE || s.OutputReg[1] == 2 || s.OutputReg[1] == 3 || s.OutputReg[1] == 7) &&
			value == ((ack + 1) & 0x7F);
		if(header || block) {
			if(!_upload) _uploadStart = s.Cycle;
			_upload = true;
			return;
		}
		// Requests can repeat until the live SPC is ready. Only the
		// completed upload should reach the real-time playback instance.
		if(_upload) Invalid = true;
		else if(value && value != 0x10 && value != 0x11) {
			Queue({value, {in[1], in[2], in[3]}, false, 0, mask});
		}
	}
};
}
