#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Benkei Gaiden: a resident IPL-like uploader leaves the port-2
// request (0A) latched. Music starts on port 0 after the handoff.
class MusicLatch final : public Transfer
{
public:
	static constexpr const char* Profile = "MusicLatch Load0A Song0 Effect1 Control2";
	MusicLatch() : Transfer(Protocol::MusicLatch) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !x.Port && !s.RomEnabled && x.Value == 0xCC && x.Mask == 14 &&
			!memcmp(s.OutputReg, "\xAA\xBB\x0A", 3) && s.NewCpuRegs[1] == 1;
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		const auto* out = s.OutputReg;
		if(Detect(x) || (!x.Port && x.Value == 0xFF && out[2] == 10)) Begin();
		if(_upload) {
			if(!x.Port && out[1] == 0xBB && out[0] == s.NewCpuRegs[0] && x.Value == uint8_t(out[0]+1)) Data();
			if(!x.Port && !out[1] && out[2] == 10 && !s.NewCpuRegs[0] && x.Value <= 1) Finish();
			return;
		}
		if(x.Port == 3) _written = 8;
		else if(x.Port == 2) {
			Queue({x.Value, {0, 0, s.NewCpuRegs[3]}, false, 2, _written});
			_written = 0;
		} else Queue({x.Value, {}, false, x.Port});
	}
};
}
