#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Lennus: a high strobe consumes a port 2/3 word, the low strobe
// releases it. Command 01 streams samples through the same handshake.
class InverseWord final : public Transfer
{
public:
	static constexpr const char* Profile = "InverseWord Ready6587 Ack80";
	InverseWord() : Transfer(Protocol::InverseWord) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && !x.Port && x.Value == 0x80 && (x.Mask == 4 || x.Mask == 12) &&
			s.OutputReg[0] == 0x80 && s.OutputReg[2] == 0x65 && s.OutputReg[3] == 0x87;
	}

	bool Acknowledged(SpcState& s, const Command&) override
	{
		if(_phase == Phase::Acknowledge && !s.OutputReg[0]) {
			SetPort(s, 0, 0);
			_phase = Phase::Release;
		}
		return _phase == Phase::Release && s.OutputReg[0] == 0x80;
	}

	void EndFrame(const SpcState& s) override
	{
		if(_upload && s.Cycle - _lastWrite >= 34000 && !s.NewCpuRegs[0] && s.OutputReg[0] == 0x80) Finish();
	}

	void Write(const Signal& x) override
	{
		if(x.State.RomEnabled) return;
		MarkWrite(x.State);
		const auto* in = x.State.NewCpuRegs;
		if(!Detect(x)) return;
		if(x.Mask == 4 && in[2] == 1) Begin();
		if(_upload) Data();
		else Queue({x.Value, {0, in[2], in[3]}, false, 0, 12});
	}
};
}
