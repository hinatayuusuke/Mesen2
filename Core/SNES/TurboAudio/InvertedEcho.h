#pragma once
#include "Driver.h"

namespace SnesAudio
{
class InvertedEcho final : public Driver
{
public:
	static constexpr const char* Profile = "InvertedEcho Ports01 Xor80 ByteUpload";
	InvertedEcho() : Driver(Protocol::InvertedEcho) {}

	static bool Detect(const Signal& input)
	{
		const auto& state = input.State;
		return !state.RomEnabled && state.OutputReg[2] == 0xAA && state.OutputReg[3] == 0xAA &&
			((state.OutputReg[1] == 0xBB && !state.NewCpuRegs[0] && !state.NewCpuRegs[1]) ||
				(!input.Port && input.Value && state.NewCpuRegs[0] == input.Value &&
					state.OutputReg[0] == (input.Value ^ 0x80)));
	}

	bool Evidence() const override { return _echoes && Driver::Evidence(); }

	bool Acknowledged(SpcState& s, const Command& cmd) override
	{
		return s.OutputReg[cmd.Port] == (cmd.Id ^ 0x80);
	}

	void Write(const Signal& input) override
	{
		const auto& state = input.State;
		const uint8_t port = input.Port, value = input.Value;
		MarkWrite(state);
		if(state.RomEnabled) return;
		const auto* in = state.NewCpuRegs;
		const auto* out = state.OutputReg;

		// The resident loader accepts an unphased $10 on port 1, then
		// repeats the IPL byte protocol without re-enabling the IPL ROM.
		// When restoring a state mid-transfer, the loader is already echoing
		// the previous counter with BB 00 00 on the remaining ports.
		bool loading = out[1] == 0xBB && !out[2] && !out[3] && out[0] == in[0];
		if(!_upload && port == 1 && (value == 0x10 || loading)) {
			_upload = true;
			_uploadStart = _lastWrite;
			_token = in[0];
			_written = _dataWords = 0;
		}
		if(port >= 2 || (_upload && port == 1)) {
			_written |= 1 << port;
			return;
		}
		uint8_t mask = _written;
		_written = 0;
		if(_upload) {
			// Data counters wrap through zero. Block headers skip a token
			// and write both destination bytes. Only a zero flag ends the load.
			uint8_t nextBlock = uint8_t(_token + 2);
			if(mask == 2 && out[1] == 0xBB && out[0] == _token && value == uint8_t(_token + 1)) {
				if(_dataWords < 16) ++_dataWords;
			} else if(mask == 0x0E && !in[1] && out[1] == 0xBB && out[0] == _token &&
				value == (nextBlock ? nextBlock : 1)) {
				_sawTransfer |= _dataWords >= 16;
				_upload = false;
				Synchronize = true;
			}
			_token = _upload ? value : 0;
			return;
		}

		// Each port has its own phase. Retrying a latched command is common
		// until the full byte comes back with bit 7 inverted. A changed phase
		// with the same low bits is a new sound (e.g. the next dialogue tick).
		if(in[port] == value) {
			if(out[port] == (value ^ 0x80) && _token != value) {
				if(_echoes < 2) ++_echoes;
				_token = value;
			}
			return;
		}
		Queue({ value, { 0, in[2], in[3] }, false, port, mask });
	}
};
}
