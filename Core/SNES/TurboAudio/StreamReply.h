#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Lennus II, Mystic Ark and Wonder Project J upload through E0/E4-E8 and FF words.
// Every strobe clears the input latches and advances the port-1 reply.
class StreamReply final : public Transfer
{
public:
	static constexpr const char* Profile = "StreamReply HeaderE0 Counter1";
	StreamReply() : Transfer(Protocol::StreamReply) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && !x.Port && x.Value == 0xE0 && x.Mask == 12 &&
			!s.NewCpuRegs[0] && !s.NewCpuRegs[1] && !s.OutputReg[0] &&
			!s.OutputReg[2] && !s.OutputReg[3] && (s.OutputReg[1] == 1 || s.OutputReg[1] == 2 ||
				(s.OutputReg[1] == 4 && !s.NewCpuRegs[2] && s.NewCpuRegs[3] == 0x14));
	}

	void EndFrame(const SpcState& s) override
	{
		if(_upload && s.Cycle - _lastWrite >= 34000 && !s.NewCpuRegs[0]) Finish();
	}

	void Send(SpcState& s, Command& c) override
	{
		_token = s.OutputReg[1];
		Driver::Send(s, c);
	}

	bool Acknowledged(SpcState& s, const Command&) override
	{
		return s.OutputReg[1] != _token && !s.NewCpuRegs[0];
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		if(x.Port) return;
		const uint8_t id = x.Value;
		if(id == 0xE0 && (x.Mask & 12) == 12) Begin();
		if(_upload) {
			if(id == 0xFF || id == 0xFE || id == 0xE0 || (id >= 0xE4 && id <= 0xE8)) {
				if(!_dataWords || s.OutputReg[1] == _reply) Data();
				else if(_dataWords < 16) _dataWords = 0;
				_reply = s.OutputReg[1] + 1;
				return;
			}
			Finish();
		}
		if(x.Mask == 14 && id != 0xFF && id != 0xFE) {
			const auto* in = s.NewCpuRegs;
			Queue({id, {in[1], in[2], in[3]}, false, 0, 14});
		}
	}

private:
	uint8_t _reply = 0;
};
}
