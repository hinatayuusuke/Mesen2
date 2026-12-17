#pragma once
#include "Driver.h"

namespace SnesAudio
{
class ToggleEcho final : public Driver
{
	static bool ToggleReady(const SpcState& state)
	{
		return !state.RomEnabled && state.OutputReg[2] == 0x68 && state.OutputReg[3] == 0x09;
	}

	static bool ToggleLoading(const SpcState& state)
	{
		return !state.RomEnabled && state.OutputReg[2] == 0x65 && state.OutputReg[3] == 0x02;
	}

public:
	static constexpr const char* Profile = "ToggleEcho Ports01 Load3E Ready6809";
	ToggleEcho() : Driver(Protocol::ToggleEcho) {}

	static bool Detect(const Signal& input)
	{
		const auto& state = input.State;
		return input.Port < 2 && (ToggleReady(state) || (!input.Port && ToggleLoading(state))) &&
			((input.Value ^ state.OutputReg[input.Port]) & 0x80);
	}

	bool Boundary(const SpcState& s) const override { return ToggleReady(s); }

	bool Idle(const SpcState& s, const Command& cmd) const override
	{
		return ToggleReady(s) && s.OutputReg[cmd.Port] == s.NewCpuRegs[cmd.Port];
	}

	void Send(SpcState& s, Command& cmd) override
	{
		cmd.Id = (cmd.Id & 0x7F) | ((s.OutputReg[cmd.Port] ^ 0x80) & 0x80);
		Driver::Send(s, cmd);
	}

	void Write(const Signal& input) override
	{
		const auto& state = input.State;
		const uint8_t port = input.Port, value = input.Value;
		MarkWrite(state);
		if(state.RomEnabled) return;
		const bool loading = ToggleLoading(state);
		const bool edge = ((value ^ state.OutputReg[port]) & 0x80) != 0;
		// The loader changes the signature on ports 2/3. Recognize it even
		// after a mid-transfer restore, when the initial 3E/BE was missed.
		if(!_upload && (loading || (!port && ToggleReady(state) && edge && (value & 0x7F) == 0x3E))) {
			_upload = true;
			_uploadStart = _lastWrite;
			_echoPending = _written = _dataWords = 0;
		}
		if(port >= 2) {
			_written |= 1 << port;
			return;
		}
		const auto* in = state.NewCpuRegs;
		if(_upload) {
			if(!port && loading && edge && state.OutputReg[0] == in[0]) {
				// Address and data words alternate bit 7. Only 01/81 in
				// loader mode ends the transfer, including short blocks.
				if((value & 0x7F) == 1) {
					_sawTransfer |= _dataWords >= 16;
					_upload = false;
					Synchronize = true;
				} else if(_written == 0x0C && !(value & 0x3F) && _dataWords < 16) {
					++_dataWords;
				}
			}
			_written = 0;
			return;
		}

		// Each port toggles bit 7 independently and echoes the entire byte.
		// In particular, 80 followed by 00 plays the same effect twice.
		if(ToggleReady(state) && edge) {
			_echoPending |= 1 << port;
			Queue({ value, { 0, in[2], in[3] }, false, port, _written });
		}
		_written = 0;
	}
};
}
