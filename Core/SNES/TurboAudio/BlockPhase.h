#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// The Blue Crystal Rod: 08 opens each block. The data phase alternates
// 01/81 on port 0. A standalone 80 returns to the command channel.
class BlockPhase final : public Transfer
{
public:
	static constexpr const char* Profile = "BlockPhase Load08 End80 Echo1";
	BlockPhase() : Transfer(Protocol::BlockPhase) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && !x.Port && x.Mask == 12 && x.Value == 1 &&
			s.NewCpuRegs[0] == 8 && s.OutputReg[0] == 1 && s.OutputReg[1] == 8;
	}

	bool Acknowledged(SpcState& s, const Command& c) override { return s.OutputReg[1] == c.Id; }

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		if(x.Port) return;
		const auto* out = s.OutputReg;
		if(Detect(x) || (!x.Mask && x.Value == 8 && (out[0] & 0x7F) == 2)) Begin();
		if(_upload) {
			if(out[1] == 8 && (x.Value & 0x7F) == 1 && x.Value == out[0]) Data();
			if(!x.Mask && x.Value == 0x80 && out[1] == 8 && (out[0] & 0x7F) == 2) Finish();
			return;
		}
		const auto* in = s.NewCpuRegs;
		Queue({x.Value, {in[1], in[2], in[3]}, false, 0, x.Mask});
	}
};
}
