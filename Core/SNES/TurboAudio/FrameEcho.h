#pragma once
#include "Transfer.h"

namespace SnesAudio
{
// Dark Law: the counter on port 3 changes even on silent frames.
// Only forward actual events. Empty frames must not restart verification.
class FrameEcho final : public Transfer
{
	uint64_t _nextTick = 0;
	uint64_t _lastTick = 0;
	uint64_t _interval = 34076; // 32 kHz x 64 ticks / NTSC frame rate
public:
	static constexpr const char* Profile = "FrameEcho Ready0203 Strobe3";
	FrameEcho() : Transfer(Protocol::FrameEcho) {}

	static bool Detect(const Signal& x)
	{
		const auto& s = x.State;
		return !s.RomEnabled && !x.Port && (x.Value == 1 || x.Value == 2) &&
			s.OutputReg[0] <= 1 && s.OutputReg[1] == 2 && s.OutputReg[2] == 3 &&
			(x.Mask == 2 || x.Mask == 6 || x.Mask == 14);
	}

	void OnSnapshot() override { _nextTick = _lastTick = 0; }

	// The sequencer consumes port-3 frame ticks even when no effect is
	// pending. Pace them on the player clock, preserving the first tick's
	// phase and measuring the interval from consecutive live writes.
	template<class Run>
	bool AdvanceClock(SpcState& s, uint64_t target, Run run)
	{
		while(_nextTick && _nextTick <= target) {
			if(s.Cycle < _nextTick) run(_nextTick);
			if(s.StopState != SnesCpuStopState::Running) return false;
			if(_commands.empty()) {
				SetPort(s, 0, 0);
			} else {
				auto& cmd = _commands.front();
				cmd.ArgumentMask = 6;
				Send(s, cmd);
				_commands.pop_front();
			}
			SetPort(s, 3, uint8_t(s.NewCpuRegs[3] + 1));
			_nextTick += _interval;
		}
		run(target);
		return s.StopState == SnesCpuStopState::Running;
	}

	void Write(const Signal& x) override
	{
		const auto& s = x.State;
		if(s.RomEnabled) return;
		const auto* in = s.NewCpuRegs;
		if(Detect(x)) {
			MarkWrite(s);
			Begin();
		}
		if(_upload) {
			MarkWrite(s);
			if(!x.Port && s.OutputReg[0] == in[0] && x.Value == uint8_t(in[0] + 1)) Data();
		}
		if(x.Port == 3 && x.Mask == 14 && s.OutputReg[1] == 2 && s.OutputReg[2] == 3) {
			Finish();
			if(Playing && !Synchronize) {
				if(!_nextTick) _nextTick = s.Cycle;
				auto elapsed = s.Cycle - _lastTick;
				if(elapsed >= 33000 && elapsed < 35000) _interval = elapsed;
				_lastTick = s.Cycle;
			}
			if(in[0]) {
				MarkWrite(s);
				Queue({in[0], {in[1], in[2], x.Value}, false, 0, 14});
			}
		}
	}
};
}
