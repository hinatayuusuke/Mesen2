#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Ogre Battle echoes the receiver's current ticket to submit a command.
// A new player may be at a different ticket from the live SPC.
class ReplyStrobe final : public Transfer
{
public:
	static constexpr const char* Profile = "ReplyStrobe LoadFE Ticket3";
	ReplyStrobe() : Transfer(Protocol::ReplyStrobe) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && x.Port == 3 && x.Value == s.OutputReg[3] &&
			s.NewCpuRegs[0] == 0xFE && !s.NewCpuRegs[1] && !s.NewCpuRegs[2] &&
			s.OutputReg[2] == 0xFF;
	}

	void Send(SpcState& s, Command& c) override
	{
		c.Args[2] = s.OutputReg[3];
		Driver::Send(s, c);
	}

	bool Acknowledged(SpcState& s, const Command& c) override { return s.OutputReg[3] != c.Args[2]; }

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		if(Detect(x)) {
			Begin();
			return;
		}
		if(_upload && !x.Port && s.OutputReg[0] == s.NewCpuRegs[0] && x.Value == uint8_t(s.OutputReg[0]+1)) Data();
		if(x.Port != 3 || x.Value != s.OutputReg[3] || s.OutputReg[2] != 0xFF || s.OutputReg[1] == 0xBB) return;
		const auto* in = s.NewCpuRegs;
		if(_upload && x.Value == 1 && !memcmp(s.OutputReg, "\xFF\xFF\xFF", 3)) Finish();
		else if(!_upload) Queue({in[0], {in[1], in[2], x.Value}, false, 0, 14});
	}
};
}
