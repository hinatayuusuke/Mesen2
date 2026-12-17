#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Elnard keeps BB on the reply port in both loader and music code.
// The zero address and skipped counter value end the final block.
class ResidentEcho final : public Transfer
{
public:
	static constexpr const char* Profile = "ResidentEcho LoaderBB EndAddress0";
	ResidentEcho() : Transfer(Protocol::ResidentEcho) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		// Shin Momotarou uses the same CC/AA BB handshake, but starts
		// the resident loader via port 1, leaving port 0 at zero.
		return !s.RomEnabled && !x.Port && x.Value == 0xCC && x.Mask == 14 &&
			s.OutputReg[0] == 0xAA && s.OutputReg[1] == 0xBB &&
			s.NewCpuRegs[0] == 0xFF && s.NewCpuRegs[1] == 0xFF;
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		if(x.Port) return;
		auto* in = s.NewCpuRegs;
		const uint8_t ack = s.OutputReg[0];
		if(Detect(x) || (!x.Mask && x.Value == 0xFF && s.OutputReg[1] == 0xBB)) Begin();
		if(_upload) {
			if(ack == in[0] && x.Value == uint8_t(ack + 1)) Data();
			if(x.Mask == 14 && !in[1] && !in[2] && !in[3] && ack == in[0] &&
				x.Value == uint8_t(ack + 2)) Finish();
			return;
		}
		if(x.Mask == 14 && (x.Value || in[0])) Queue({x.Value, {in[1], in[2], in[3]}, false, 0, 14});
	}
};
}
