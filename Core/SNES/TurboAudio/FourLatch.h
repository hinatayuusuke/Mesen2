#pragma once
#include "Driver.h"

namespace SnesAudio
{
// Heisei Shin Onigashima repeatedly refreshes each of four independent
// inputs. Only changes matter, including a release between text sounds.
class FourLatch final : public Driver
{
public:
	static constexpr const char* Profile = "FourLatch Ready80 Echo0123";
	FourLatch() : Driver(Protocol::FourLatch) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && !x.Port && x.Value == 1 && x.Mask == 14 &&
			s.OutputReg[0] == 0x80 && !s.OutputReg[1] && !s.OutputReg[2] &&
			!s.OutputReg[3] && !s.NewCpuRegs[0] && !s.NewCpuRegs[1] &&
			!s.NewCpuRegs[2] && !s.NewCpuRegs[3];
	}

	bool Acknowledged(SpcState& s, const Command& c) override
	{
		return (!c.Port && !c.Id) || s.OutputReg[c.Port] == c.Id;
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		const auto old = s.NewCpuRegs[x.Port];
		if(s.RomEnabled || old == x.Value) return;
		MarkWrite(s);
		if(old && old == s.OutputReg[x.Port] && _echoes < 2) ++_echoes;
		Queue({x.Value, {}, false, x.Port});
	}
};
}
