#pragma once
#include "Driver.h"

namespace SnesAudio
{
class Echo7 final : public PortZero
{
public:
	static constexpr const char* Profile = "Echo7 Modes237 EndF0 AutoClear";
	Echo7() : PortZero(Protocol::Echo7) {}

	// A run of at least 16 echoed words must precede the paired F0.
	// F0 by itself is also a legitimate sound command.
	static bool Terminator(const Signal& input, unsigned words)
	{
		const auto& s = input.State;
		return !s.RomEnabled && words >= 16 && input.Mask == 2 && input.Value == 0xF0 &&
			s.NewCpuRegs[1] == 0xF0 && s.OutputReg[1] == 2 &&
			s.OutputReg[0] < 0x80 && s.OutputReg[0] == s.NewCpuRegs[0];
	}

	void ConfirmTransfer() { _sawTransfer = Synchronize = true; }

	bool Idle(const SpcState& s, const Command&) const override { return !s.NewCpuRegs[0]; }
	bool Acknowledged(SpcState& s, const Command&) override { return !s.NewCpuRegs[0]; }

	void Strobe(const SpcState& state, uint8_t mask, uint8_t value) override
	{
		if(state.RomEnabled) return;
		const auto* in = state.NewCpuRegs;
		const uint8_t ack = state.OutputReg[0];
		const uint8_t mode = state.OutputReg[1];
		const uint8_t next = (ack + 1) & 0x7F;

		// The live driver receives the song request first. Its initial reply
		// can take several seconds at boot. Time the upload from the first
		// block, and let the player finish the previous song in the meantime.
		bool song = value == 0x10 || value == 0x11 || value == 0x14 || value == 0x15;
		if((mask == 6 && song) || (!mask && value == 0xFE)) return;

		// Mode 3 sends triples. Modes 2 and 7 (battle transitions) send
		// words. F0 between blocks carries a new mode and address. Outside
		// the loader F0 with argument 02 is a regular control command.
		bool words = mode == 2 || mode == 7;
		bool header = mask == 0x0E && (in[1] == 2 || in[1] == 3 || in[1] == 7) &&
			(value == next || (value == 0xF0 && (words || mode == 3)));
		bool data = ((words && mask == 0x0C) || (mode == 3 && mask == 0x0E)) &&
			ack == in[0] && value == next;
		if(_upload || header || data) {
			if(!_upload) {
				_upload = true;
				_uploadStart = _lastWrite;
			}
			// Only the paired F0 terminator lacks a new address.
			if(mask == 2 && value == 0xF0 && in[1] == 0xF0 && ack == in[0]) {
				_upload = false;
				Synchronize = true;
			} else if(!header && !data) {
				Invalid = true;
			}
			return;
		}

		// Menu and battle effects can be single strobes, or carry two or
		// three arguments. The SPC clears its input latch without a CPU write.
		// Live A Live sends its FC mode change with only port 1.
		bool modeChange = value == 0xFC && mask == 2 && (in[1] == 5 || in[1] == 7);
		if(!value || (!modeChange && mask != 0 && mask != 6 && mask != 0x0E)) {
			Invalid = true;
			return;
		}
		Queue({ value, { in[1], in[2], in[3] }, false, 0, mask });
	}
};
}
