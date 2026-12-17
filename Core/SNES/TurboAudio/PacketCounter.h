#pragma once
#include "Driver.h"

namespace SnesAudio
{
// DQ I/II writes the payload high word first, then a low word with
// the command on port 0. The SPC owns the rolling reply counter.
class PacketCounter final : public Driver
{
	bool _tracking = false;
public:
	static constexpr const char* Profile = "PacketCounter High23 Low01 Reply0";
	PacketCounter() : Driver(Protocol::PacketCounter) {}

	static bool Detect(const Signal& input)
	{
		const auto& s = input.State;
		return !s.RomEnabled && !input.Port && input.Value == 7 && (input.Mask & 12) == 12 &&
			!memcmp(s.OutputReg, "\x19\x67\x07\x04", 4);
	}

	bool Idle(const SpcState& s, const Command&) const override { return !s.NewCpuRegs[0]; }
	bool Acknowledged(SpcState& s, const Command&) override { return !s.NewCpuRegs[0]; }

	void Write(const Signal& input) override
	{
		const auto& s = input.State;
		if(s.RomEnabled) return;
		MarkWrite(s);
		if(input.Port >= 2) {
			_written |= 1 << input.Port;
		} else if(!input.Port) {
			if((input.Mask & 12) != 12 || !input.Value || s.NewCpuRegs[0]) {
				Invalid = true;
				return;
			}
			_pending = {input.Value, {0, s.NewCpuRegs[2], s.NewCpuRegs[3]}, false, 0, 14};
			if(_tracking && _token != s.OutputReg[0]) Invalid = true;
			_token = s.OutputReg[0] + 1;
			_tracking = !Detect(input);
		} else if(_pending.Id) {
			_pending.Args[0] = input.Value;
			switch(_pending.Id) {
				case 7:
				case 1:
					if(!_upload) _uploadStart = s.Cycle;
					_upload = true;
					_dataWords = 0;
					break;
				case 2: break; // Address for a new data block.
				case 3:
					if(_dataWords < 16) ++_dataWords;
					break;
				case 4:
				case 6:
					_sawTransfer |= _dataWords >= 16;
					_upload = false;
					Synchronize = true;
					break;
				default: Queue(_pending); break;
			}
			_pending = {};
			_written = 0;
		}
	}
};
}
