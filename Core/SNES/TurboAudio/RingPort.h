#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Otogirisou rotates its payload through 1, 2 and 3. The bottom two
// bits of port 0 select the byte. The high bits distinguish commands
// from data, including the two strobes used to advance the text.
class RingPort final : public Transfer
{
public:
	static constexpr const char* Profile = "RingPort Cycle123 Data40";
	RingPort() : Transfer(Protocol::RingPort) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && !x.Port && x.Value >= 1 && x.Value <= 3 &&
			x.Mask == (1 << x.Value) && s.OutputReg[0] == x.Value % 3 + 1 &&
			(s.OutputReg[1] & 0x40) && !s.OutputReg[2] && !s.OutputReg[3];
	}

	bool Ready(const SpcState& s) const override { return s.PC < 0xFFC0; }

	void EndFrame(const SpcState& s) override
	{
		if(_upload && s.Cycle - _lastWrite >= 34000) Finish();
	}

	bool Acknowledged(SpcState& s, const Command& c) override
	{
		return s.OutputReg[0] == (c.Id & 3);
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(!Ready(s)) return;
		MarkWrite(s);
		if(x.Port) return;
		if(x.Value >= 1 && x.Value <= 3 && x.Mask == (1 << x.Value)) {
			Begin();
			if(!_dataWords || x.Value == _token % 3 + 1) Data();
			else if(_dataWords < 16) _dataWords = 0;
			_token = x.Value;
		} else if(!x.Value || (x.Value == 5 && x.Mask == 2)) {
			Begin();
		}
		if(_upload || !x.Mask) return;
		const auto* in = s.NewCpuRegs;
		if((x.Value & 3) && x.Mask == (1 << (x.Value & 3)))
			Queue({x.Value, {in[1], in[2], in[3]}, false, 0, x.Mask});
	}
};
}
