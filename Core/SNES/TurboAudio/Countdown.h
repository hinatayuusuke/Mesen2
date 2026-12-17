#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// ONI: port 1 selects commands or sample data. Port 0 counts down
// the words remaining and is echoed on output 1, including zero.
class Countdown final : public Transfer
{
public:
	static constexpr const char* Profile = "Countdown Ready3F Echo1 Mode1";
	Countdown() : Transfer(Protocol::Countdown) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !x.Port && !s.RomEnabled && x.Mask == 14 && s.OutputReg[0] == 0x3F &&
			!s.OutputReg[1] && !s.NewCpuRegs[0] && s.NewCpuRegs[1] == 1 && x.Value >= 16;
	}

	// A song request may span several frames while the SPC starts it.
	// Never snapshot a partially consumed command or a data block.
	bool CanSync(const SpcState& s) const override
	{
		return Driver::CanSync(s) && !s.NewCpuRegs[0] && !s.NewCpuRegs[1];
	}

	// A fourfold speedup can enqueue a burst of four-word volume updates
	// before the sound CPU has finished starting the song.
	unsigned QueueLimit() const override { return 128; }

	bool Acknowledged(SpcState& s, const Command& c) override { return s.OutputReg[1] == c.Id; }

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled || s.OutputReg[0] != 0x3F) return;
		MarkWrite(s);
		_written = x.Port ? x.Mask : 0;
		if(x.Port) return;
		const auto* in = s.NewCpuRegs;
		if(x.Value && x.Mask == 14 && in[1] == 1) Begin();
		if(_upload) {
			if(s.OutputReg[1] != in[0] || (in[0] && x.Value != in[0] - 1)) Invalid = true;
			else if(x.Value) Data();
			else if(in[0] == 1 && !x.Mask) Finish();
			return;
		}
		if(!in[1]) Queue({x.Value, {0, in[2], in[3]}, false, 0, x.Mask});
	}
};
}
