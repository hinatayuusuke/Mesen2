#pragma once
#include "Echo.h"

namespace SnesAudio
{
// Early Square: sequence bytes on port 2, then samples and two-byte
// directory entries. Only the final pair has no port-2/3 payload.
class ByteEcho final : public Echo
{
	bool _ending = false;
public:
	static constexpr const char* Profile = "ByteEcho Bytes2 Triples123 Directory01";
	ByteEcho() : Echo(Protocol::ByteEcho) {}

	void Write(const Signal& input) override
	{
		// Trailing clears after directory uploads and fades are not new arguments.
		if(input.Port && !input.Value && !_upload && !input.State.NewCpuRegs[0]) return;
		PortZero::Write(input);
	}

	void Strobe(const SpcState& s, uint8_t mask, uint8_t value) override
	{
		if(s.RomEnabled) return;
		const auto* in = s.NewCpuRegs;
		const auto ack = s.OutputReg[0];
		if(!_upload && ((mask == 4 && value == uint8_t(ack + 1)) ||
			(value == 1 && (mask & 4) && in[2] == 0x10 && !ack))) {
			_upload = true;
			_uploadStart = s.Cycle;
			_pending = {};
		}
		if(!_upload) {
			Echo::Strobe(s, mask, value);
			return;
		}
		if(ack != in[0] || (value && value != uint8_t(ack + 1) && !(ack == 0xFF && value == 1))) {
			Invalid = true;
		} else if(_ending && mask == 2 && !value && !in[1]) {
			_ending = _upload = false;
			_sawTransfer = Synchronize = true;
		} else {
			_ending = mask == 2 && value && !in[1];
		}
	}
};
}
