#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Majo-tachi no Nemuri uses a B6 transfer with a port-1 counter
// and can also return to the IPL via E2 during a scene change.
class StoryEcho final : public Transfer
{
	bool _ipl = false;
public:
	static constexpr const char* Profile = "StoryEcho Ready34 TransferB6 IPL_E2";
	StoryEcho() : Transfer(Protocol::StoryEcho) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && x.Port == 1 && x.Value == 1 && !s.NewCpuRegs[1] &&
			!memcmp(s.OutputReg, "\x34\x00\xB6", 3);
	}

	bool Ready(const SpcState& s) const override { return _ipl || !s.RomEnabled; }

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled && !_ipl) return;
		const auto* in = s.NewCpuRegs;
		const auto* out = s.OutputReg;
		if(!_upload && x.Port == 3 && x.Value == 0xE2 && out[0] == 0x34) {
			MarkWrite(s);
			Begin();
			_ipl = true;
		}
		if(_ipl) {
			MarkWrite(s);
			if(!x.Port && s.RomEnabled && out[0] == in[0] && x.Value == uint8_t(in[0] + 1)) Data();
			if(!s.RomEnabled && out[0] == 0x34 && x.Value != 0xE2 && _dataWords >= 16) {
				_ipl = false;
				Finish();
			}
			return;
		}
		if(x.Port == 2 && x.Value == 0xB6 && out[0] == 0x34) {
			MarkWrite(s);
			Begin();
		}
		if(Detect(x)) {
			MarkWrite(s);
			Begin();
		}
		if(_upload) {
			MarkWrite(s);
			if(x.Port == 1 && in[1] == out[1] && x.Value == uint8_t(out[1] + 1)) Data();
			if(x.Port == 2 && !x.Value && !in[1] && out[1] && out[2] == 0xB6) Finish();
			return;
		}
		if(out[0] != 0x34 || x.Port < 2 || x.Value == in[x.Port]) return;
		MarkWrite(s);
		Queue({x.Value, {}, false, x.Port});
	}
};
}
