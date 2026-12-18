#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Yadamon and Yakouchuu use a resident byte loader. Their handoffs
// skip three and four tokens respectively. Playback commands differ.
class PageLoader final : public Transfer
{
	bool _effectsOnZero = false;
	bool _end = false;

	static bool Header(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && !x.Port && x.Value == 0xCC && x.Mask == 14 &&
			s.NewCpuRegs[0] == 0xFF && s.NewCpuRegs[1] == 1 &&
			!memcmp(s.OutputReg, "\xAA\xBB\x00\x00", 4);
	}

public:
	static constexpr const char* Profile = "PageLoader Skip34 EchoPorts";
	PageLoader() : Transfer(Protocol::PageLoader) {}

	static bool Detect(const Signal& x)
	{
		const auto* in = x.State.NewCpuRegs;
		return Header(x) && !in[2] && (in[3] == 0x18 || in[3] == 0x1C);
	}

	bool Acknowledged(SpcState& s, const Command& c) override
	{
		if(c.Id == 0x80 && !c.Port && c.ArgumentMask == 2) {
			if(s.OutputReg[1] != c.Args[0]) return false;
			SetPort(s, 0, 0xFD);
			return true;
		}
		return !c.Id || s.OutputReg[c.Port] == c.Id;
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled) return;
		const auto* in = s.NewCpuRegs;
		const auto* out = s.OutputReg;
		if(Header(x)) {
			MarkWrite(s);
			Begin();
			_end = false;
		}
		if(_upload) {
			MarkWrite(s);
			if(x.Port || out[1] != 0xBB) return;
			if(_end && !x.Value && !x.Mask) {
				_end = false;
				Finish();
			} else if(x.Value == uint8_t(out[0] + 1) && out[0] == in[0]) {
				Data();
			} else if(!in[1] && (x.Mask & 2)) {
				uint8_t skip = x.Value - out[0];
				if(skip == 3 || skip == 4 || (skip == 6 && x.Value == 3)) {
					_effectsOnZero = skip != 4;
					_end = true;
				}
			}
			return;
		}
		// A state load can skip the loader. Identify the idle FD latch
		// before queuing its parameter as an independent effect.
		if(in[0] == 0xFD && in[3] == 0xF8) _effectsOnZero = true;
		if(x.Value == in[x.Port]) return;
		MarkWrite(s);
		if(_effectsOnZero || (!x.Port && x.Value == 0x80 && x.Mask == 2)) {
			if(!x.Port && x.Value == 0x80) Queue({x.Value, {in[1]}, false, 0, 2});
			else if(!x.Port && x.Value != 0xFD) Synchronize = true;
		} else if(x.Port) {
			Queue({x.Value, {}, false, x.Port});
		} else if(x.Value != 0xFF) {
			Synchronize = true;
		}
	}
};
}
