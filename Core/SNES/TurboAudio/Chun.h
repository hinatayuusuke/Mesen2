#pragma once
#include "Driver.h"

namespace SnesAudio
{
class Chun final : public PortZero
{
	static bool ChunAcknowledged(const SpcState& state)
	{
		return (state.OutputReg[0] >> 7) == (state.NewCpuRegs[0] & 1);
	}
	unsigned _triples = 0;

public:
	static constexpr const char* Profile = "Chun ToggleBit0 AckBit7 Triples123";
	Chun() : PortZero(Protocol::Chun) {}

	static bool Detect(const Signal& input)
	{
		const auto& state = input.State;
		if(input.Port) return false;
		return Handoff(state, input.Mask, input.Value) || (!state.RomEnabled && input.Mask == 0x0E &&
			input.Value <= 1 && input.Value != (state.OutputReg[0] >> 7) && !memcmp(state.OutputReg + 2, "FT", 2));
	}

	static bool Handoff(const SpcState& s, uint8_t mask, uint8_t value)
	{
		return !value && mask == 0x0E && !memcmp(s.NewCpuRegs, "Chun", 4) && !memcmp(s.OutputReg, "SOFT", 4);
	}

	void EndFrame(const SpcState& s) override
	{
		if(!ChunAcknowledged(s)) return;
		if(_awaitAck && _echoes < 2) ++_echoes;
		_awaitAck = false;
		if(!(s.OutputReg[0] & 0x40)) _awaitLength = false;
	}

	bool Idle(const SpcState& s, const Command&) const override { return ChunAcknowledged(s); }
	bool Acknowledged(SpcState& s, const Command&) override { return ChunAcknowledged(s); }

	void Send(SpcState& s, Command& cmd) override
	{
		// Polling can change the phases independently on each SPC.
		for(int i = 0; i < 3; ++i) SetPort(s, i + 1, cmd.Args[i]);
		SetPort(s, 0, (s.OutputReg[0] >> 7) ^ 1);
	}

	void Strobe(const SpcState& state, uint8_t mask, uint8_t value) override
	{
		if(Handoff(state, mask, value)) {
			_triples = _echoes = _dataWords = 0;
			_upload = _awaitAck = _awaitLength = _sawTransfer = Synchronize = false;
			return;
		}
		if(state.RomEnabled) return;
		const uint8_t* args = state.NewCpuRegs + 1;
		const uint8_t ack = state.OutputReg[0];

		// A strobe toggles bit 0, including for command zero. Bit 7 of the
		// return port acknowledges the previous strobe. Other bits are status.
		if(!mask && !value && !state.NewCpuRegs[0]) return;
		if((value & 0x7E) || (value & 1) == (ack >> 7) || (mask != 2 && mask != 6 && mask != 0x0E)) {
			Invalid = true;
			return;
		}

		if(value & 0x80) {
			if(!_triples || mask != 0x0E) {
				Invalid = true;
				return;
			}
			if(_dataWords < 16) ++_dataWords;
			if(--_triples == 0) {
				_upload = false;
				_sawTransfer |= _dataWords >= 16;
				Synchronize = true;
			}
			return;
		}

		// An asset request can hit the SPC cache. Only bit 6 set in its
		// acknowledgement asks the CPU to follow with a byte count and data.
		if(_awaitLength) {
			_awaitLength = false;
			if(ack & 0x40) {
				if(mask != 6) {
					Invalid = true;
					return;
				}
				unsigned length = args[0] | (unsigned(args[1]) << 8);
				// The sender subtracts three until negative, including a final
				// padded triple when the byte count is a multiple of three.
				_triples = length / 3 + 1;
				_upload = true;
				_uploadStart = _lastWrite;
				return;
			}
		}
		if(mask == 6 && (args[0] == 0 || args[0] == 0x0B || args[0] == 0x10 || args[0] == 0x13)) {
			_awaitLength = true;
			return;
		}
		// The live CPU polls effect completion in tight loops. Its answer
		// always comes from the live SPC and never belongs in the sound queue.
		if(args[0] == 0x09) return;
		_awaitAck = true;
		Queue({ args[0], { args[0], args[1], args[2] } });
	}
};
}
