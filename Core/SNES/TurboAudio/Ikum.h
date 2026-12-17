#pragma once
#include "Driver.h"

namespace SnesAudio
{
// IKUM0507 uses a CPU sequencer. Predict its packets during verification
// and only start the private sequencer at the end of a complete tick.
class Ikum final : public Driver
{
public:
	static constexpr const char* Profile = "IKUM0507 SequencerC505B9 Packed0D80";
	Ikum() : Driver(Protocol::Ikum) {}

	static bool Detect(const Signal& input)
	{
		const auto& s = input.State;
		return input.IkumSender && !input.Port && (input.Value & 0x7F) == 5 &&
			((input.Value ^ s.OutputReg[0]) & 0x80) && Complete(s);
	}

	static bool Complete(const SpcState& s)
	{
		return s.RomEnabled && s.PC < 0xFFC0 && (s.NewCpuRegs[0] & 0x7F) == 2 &&
			s.OutputReg[0] == s.NewCpuRegs[0] && s.OutputReg[1] == 0xBB &&
			!s.OutputReg[2] && !s.OutputReg[3];
	}

	bool Ready(const SpcState& s) const override { return s.RomEnabled && s.PC < 0xFFC0; }
	bool Boundary(const SpcState& s) const override { return Complete(s); }
	bool Evidence() const override { return true; }
	bool Matched() const override { return _echoes >= 16; }
	void OnSnapshot() override { _echoes = 0; }
	void Write(const Signal&) override {} // Probing requires only the tick boundary.

	template<class Sequencer, class Player>
	void Stream(const Signal& input, Sequencer& seq, Player& player, const uint8_t* ram, uint64_t at)
	{
		if(Synchronize || Invalid) return;
		auto port = input.Port;
		auto value = input.Value;
		const auto* in = input.State.NewCpuRegs;
		if(!Playing) player.CpuWriteRegister(port, value);
		if(port) {
			_lastWrite = input.State.Cycle;
			_written |= 1 << port;
			return;
		}
		auto mask = _written;
		_written = 0;
		if(!Playing) {
			if(!seq.Match(value, mask, in)) Invalid = true;
			else if((value & 0x7F) == 2 && _echoes < 16) ++_echoes;
			return;
		}
		// The main sender is distinct from its packed transfer loop.
		if(!input.IkumSender) return;
		const auto id = value & 0x7F;
		if(id == 5) seq.Volume(in[1], at);
		else if(id == 7 && in[1] >= 8) seq.Effect(ram);
		else if(id == 0 || (id == 1 && (in[1] != 0x80 || in[2] != 0x0D)) ||
			((id == 3 || id == 6) && in[1] < 8)) Synchronize = true;
	}
};
}
