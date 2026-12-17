#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Estpolis II strobes the same command on ports 2 and 3. CDEF is the
// acknowledgement. The IPL overlay can remain mapped during playback.
class TwinStrobe final : public Transfer
{
	static bool Reply(const SpcState& s)
	{
		return s.OutputReg[2] == 0xCD && s.OutputReg[3] == 0xEF;
	}
public:
	static constexpr const char* Profile = "TwinStrobe Ports23 AckCDEF";
	TwinStrobe() : Transfer(Protocol::TwinStrobe) {}

	static bool Detect(const Signal& x)
	{
		return x.Port == 2 && !x.Value && Reply(x.State) && x.State.PC < 0xFFC0 &&
			x.State.NewCpuRegs[2] == x.State.NewCpuRegs[3] && x.State.NewCpuRegs[2];
	}

	bool Ready(const SpcState& s) const override { return s.PC < 0xFFC0; }

	bool Acknowledged(SpcState& s, const Command&) override
	{
		if(_phase == Phase::Acknowledge && Reply(s)) {
			SetPort(s, 2, 0);
			SetPort(s, 3, 0);
			_phase = Phase::Release;
		}
		return _phase == Phase::Release && !s.OutputReg[2] && !s.OutputReg[3];
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(!Ready(s)) return;
		MarkWrite(s);
		const auto* in = s.NewCpuRegs;
		if(Detect(x)) {
			uint8_t id = in[2];
			if(id == 0x0D || id == 0x11 || id == 0x13 || id == 0x14) Begin();
			if(_upload) {
				if(id == 2) Finish();
			} else if(id < 0x10) {
				if(_echoes < 2) ++_echoes;
				Queue({in[0], {in[1], id, id}, false, 0, 14});
			}
		} else if(_upload && x.Port == 2 && s.OutputReg[2] >= 0x80) Data();
	}
};
}
