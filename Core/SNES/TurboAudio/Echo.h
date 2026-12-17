#pragma once
#include "Driver.h"

namespace SnesAudio
{
class Echo : public PortZero
{
protected:
	explicit Echo(Protocol kind) : PortZero(kind) {}
public:
	static constexpr const char* Profile = "EchoPort0 WordPorts23 ReleaseZero";
	Echo() : PortZero(Protocol::Echo) {}

	bool CanSync(const SpcState&) const override { return true; }

	void Send(SpcState& s, Command& cmd) override
	{
		// Standalone strobes must leave the player's argument latches alone.
		if(cmd.ArgumentMask) {
			for(int i = 0; i < 3; ++i) SetPort(s, i + 1, cmd.Args[i]);
		}
		SetPort(s, 0, cmd.Id);
	}

	bool Acknowledged(SpcState& s, const Command& cmd) override
	{
		if(_phase == Phase::Acknowledge && s.OutputReg[0] == cmd.Id) {
			if(cmd.ClearArgument) SetPort(s, 1, 0);
			SetPort(s, 0, 0);
			_phase = Phase::Release;
		}
		return _phase == Phase::Release && !s.OutputReg[0];
	}

	void Strobe(const SpcState& state, uint8_t mask, uint8_t value) override
	{
		if(state.RomEnabled) return;
		const uint8_t ack = state.OutputReg[0];
		// Music and sample transfers send consecutive word tokens. Token
		// zero can occur in the middle of the data, so require the explicit
		// port-1/port-0 release and an echo of the final token.
		bool word = mask == 0x0C && ack == _token && value == uint8_t(_token + 1);
		if(word) {
			if(_dataWords < 32) ++_dataWords;
		} else if(mask != 2 || value) {
			_dataWords = 0;
		}
		if(!_upload && (word || (value && _pending.Id))) {
			_upload = true;
			_uploadStart = _lastWrite;
		}
		if(_upload) {
			if(!value && mask == 2 && !state.NewCpuRegs[1] && ack == _token) {
				_sawTransfer |= _dataWords >= 16;
				_dataWords = 0;
				_upload = false;
				Synchronize = true;
			}
			_pending = {};
			_token = value;
			return;
		}
		_token = value;
		if(value) {
			// Some Echo drivers (Romancing Sa-Ga 2) send menu sounds on
			// port 0 alone. Require an idle latch and the usual echo/release
			// below. A partial argument packet is still invalid.
			bool standalone = !mask && !state.RomEnabled && !state.NewCpuRegs[0] && !ack;
			if((!standalone && !(mask & 2)) || ack == value) {
				Invalid = true;
				return;
			}
			_pending.Id = value;
			_pending.ArgumentMask = mask;
			std::copy_n(state.NewCpuRegs + 1, 3, _pending.Args.begin());
		} else if(_pending.Id) {
			if(ack != _pending.Id || (mask && (mask != 2 || state.NewCpuRegs[1]))) {
				Invalid = true;
			} else {
				if(_echoes < 2) ++_echoes;
				_pending.ClearArgument = mask == 2;
				Queue(_pending);
			}
			_pending = {};
		} else if(mask) {
			Invalid = true;
		}
	}
};
}
