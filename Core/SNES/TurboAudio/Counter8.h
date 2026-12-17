#pragma once
#include "Driver.h"

namespace SnesAudio
{
class Counter8 final : public PortZero
{
	static bool CounterSignature(const SpcState& state)
	{
		return state.RomEnabled && state.PC < 0xFFC0 && state.OutputReg[2] == 0x61 && state.OutputReg[3] == 0x74;
	}

public:
	static constexpr const char* Profile = "Counter8 Echo0 Words23 Triples123";
	Counter8() : PortZero(Protocol::Counter8) {}

	static bool Detect(const Signal& input)
	{
		const auto& state = input.State;
		return !input.Port && CounterSignature(state) && input.Mask == 0x0E &&
			input.Value == uint8_t(state.OutputReg[0] + 1);
	}

	bool Ready(const SpcState& s) const override { return CounterSignature(s); }

	void EndFrame(const SpcState& s) override
	{
		_sawTransfer = _dataWords >= 16 && s.OutputReg[0] == _token;
	}

	bool Idle(const SpcState& s, const Command& cmd) const override
	{
		return cmd.Id == uint8_t(s.OutputReg[0] + 1);
	}

	// Effects contain short uploads. A full counter cycle of backlog
	// means a bulk transfer: resync instead of wrapping a pending token.
	unsigned QueueLimit() const override { return 256; }
	void Overflow() override
	{
		_commands.clear();
		Synchronize = true;
	}

	void Strobe(const SpcState& state, uint8_t mask, uint8_t value) override
	{
		if(!CounterSignature(state)) return;
		if((mask != 0x0C && mask != 0x0E) || value != uint8_t(state.OutputReg[0] + 1)) {
			_dataWords = 0;
			Invalid = true;
			return;
		}

		// Commands, parameter words and sample triples share one counter.
		// Validate a run of echoed packets, including a natural wrap to zero.
		if(state.OutputReg[0] != _token) _dataWords = 0;
		_token = value;
		if(_dataWords < 16) ++_dataWords;

		const auto* in = state.NewCpuRegs;
		Queue({ value, { in[1], in[2], in[3] }, false, 0, mask });
	}
};
}
