#include "pch.h"
#include "SNES/SnesTurboAudio.h"
#include "SNES/Spc.h"
#include "SNES/IkumSequencer.h"
#include "SNES/SnesCpu.h"
#include "SNES/DSP/Dsp.h"
#include "NES/NesTurboAudioStorage.h"
#include "Shared/MessageManager.h"

namespace
{
	// SPC ticks are counted in half-cycles, at 64 ticks per DSP sample.
	constexpr uint64_t TicksPerSecond = Spc::SpcSampleRate * 64;
	constexpr uint64_t CommandTimeout = TicksPerSecond / 3;
	constexpr uint64_t UploadTimeout = 4 * TicksPerSecond;

	// DQ6's resident SPC program keeps the IPL ROM mapped. Ports 1-3
	// initially contain "eat", then port 1 becomes a status register.
	bool CounterSignature(const SpcState& state)
	{
		return state.RomEnabled && state.PC < 0xFFC0 && state.OutputReg[2] == 0x61 && state.OutputReg[3] == 0x74;
	}

	bool IkumReady(const SpcState& state)
	{
		return state.RomEnabled && state.PC < 0xFFC0 && (state.NewCpuRegs[0] & 0x7F) == 2 &&
			state.OutputReg[0] == state.NewCpuRegs[0] && state.OutputReg[1] == 0xBB &&
			!state.OutputReg[2] && !state.OutputReg[3];
	}

	bool SplitReady(const SpcState& state)
	{
		const auto* in = state.NewCpuRegs;
		const auto* out = state.OutputReg;
		return !state.RomEnabled && in[0] <= 1 && in[0] == out[0] && in[1] == out[1] &&
			!out[2] && (out[3] & 0x20) && in[3] == out[3];
	}

	bool ToggleReady(const SpcState& state)
	{
		return !state.RomEnabled && state.OutputReg[2] == 0x68 && state.OutputReg[3] == 0x09;
	}

	bool ToggleLoading(const SpcState& state)
	{
		return !state.RomEnabled && state.OutputReg[2] == 0x65 && state.OutputReg[3] == 0x02;
	}

	bool DualEchoReady(const SpcState& state)
	{
		return !state.RomEnabled && !state.OutputReg[0] && !state.OutputReg[1] &&
			state.OutputReg[2] == 0xDD && state.OutputReg[3] == 0xEE;
	}

	bool ChunAcknowledged(const SpcState& state)
	{
		return (state.OutputReg[0] >> 7) == (state.NewCpuRegs[0] & 1);
	}
}

SnesTurboAudio::SnesTurboAudio(Spc& live, string hash) : _live(live), _hash(std::move(hash))
{
	NesTurboAudioStorage storage(_hash);
	_generation = storage.Generation();
	if(storage.IsValid()) {
		if(storage.Profile() == Profile(Protocol::SplitEcho)) _protocol = Protocol::SplitEcho;
		else if(storage.Profile() == Profile(Protocol::Ikum)) _protocol = Protocol::Ikum;
		else if(storage.Profile() == Profile(Protocol::ToggleEcho)) _protocol = Protocol::ToggleEcho;
		else if(storage.Profile() == Profile(Protocol::DualEcho)) _protocol = Protocol::DualEcho;
		else if(storage.Profile() == Profile(Protocol::Counter8)) _protocol = Protocol::Counter8;
		else if(storage.Profile() == Profile(Protocol::Echo7)) _protocol = Protocol::Echo7;
		else if(storage.Profile() == Profile(Protocol::Chun)) _protocol = Protocol::Chun;
		else if(storage.Profile() == Profile(Protocol::InvertedEcho)) _protocol = Protocol::InvertedEcho;
		_verified = storage.Profile() == Profile(_protocol);
	}
}

SnesTurboAudio::~SnesTurboAudio() = default;

string SnesTurboAudio::Profile(Protocol protocol) const
{
	// Store the validated protocol, never SPC RAM, music or save data.
	const string header = "MesenSnesTurboAudio1\n" + _hash + "\n";
	if(protocol == Protocol::SplitEcho) return header + "SplitEcho Music0 Effect1 Load3 Ready20\n";
	if(protocol == Protocol::Ikum) return header + "IKUM0507 SequencerC505B9 Packed0D80\n";
	if(protocol == Protocol::ToggleEcho) return header + "ToggleEcho Ports01 Load3E Ready6809\n";
	if(protocol == Protocol::DualEcho) return header + "DualEcho Ports01 LoadF0 ReadyDDEE\n";
	if(protocol == Protocol::Counter8) return header + "Counter8 Echo0 Words23 Triples123\n";
	if(protocol == Protocol::Echo7) return header + "Echo7 Modes237 EndF0 AutoClear\n";
	if(protocol == Protocol::InvertedEcho) return header + "InvertedEcho Ports01 Xor80 ByteUpload\n";
	if(protocol == Protocol::Chun) return header + "Chun ToggleBit0 AckBit7 Triples123\n";
	return header + "EchoPort0 WordPorts23 ReleaseZero\n";
}

bool SnesTurboAudio::DriverReady() const
{
	if(_protocol == Protocol::Ikum) {
		return _live._state.RomEnabled && _live._state.PC < 0xFFC0 &&
			!memcmp(_live._memoryManager->DebugGetWorkRam() + 0x1FF0, "IKUM0507", 8);
	}
	return _protocol == Protocol::Counter8 ? CounterSignature(_live._state) : !_live._state.RomEnabled;
}

void SnesTurboAudio::Configure(unsigned speed, bool analyze, bool playback)
{
	if(_speed != speed) _fraction = 0;
	_speed = speed;
	if(_analyze != analyze && !_verified) {
		_echoPending = _echoes = _dataWords = 0;
		_sawTransfer = false;
		Stop();
	}
	_analyze = analyze;
	if(_active && !playback) Stop();
	// Once started, keep the same song position on returning to 1x.
	if(!_player && _verified && playback && speed > 100 && DriverReady() &&
		(_protocol != Protocol::ToggleEcho || ToggleReady(_live._state)) &&
		(_protocol != Protocol::SplitEcho || SplitReady(_live._state)) &&
		(_protocol != Protocol::Ikum || IkumReady(_live._state)) &&
		!_upload && !_awaitLength && !_awaitAck && !_pending.Id && !_written && !_unsupported) {
		Snapshot();
		_active = true;
	}
}

void SnesTurboAudio::Stop()
{
	if(_ikum) _written = 0;
	_player.reset();
	_ikum.reset();
	_commands.clear();
	_phase = Phase::Ready;
	_active = false;
	_matchedSamples = 0;
}

void SnesTurboAudio::Snapshot()
{
	if(!_player) _player = std::make_unique<Spc>(_live._console, true);
	if(_protocol == Protocol::Ikum) {
		_ikum = std::make_unique<IkumSequencer>(_live._console, _live._clockRatio);
		_echoes = 0;
	}
	Spc& spc = *_player;
	spc._state = _live._state;
	spc._pendingCpuRegUpdate = _live._pendingCpuRegUpdate;
	spc._opCode = _live._opCode;
	spc._opStep = _live._opStep;
	spc._opSubStep = _live._opSubStep;
	spc._operandA = _live._operandA;
	spc._operandB = _live._operandB;
	spc._tmp1 = _live._tmp1;
	spc._tmp2 = _live._tmp2;
	spc._tmp3 = _live._tmp3;
	memcpy(spc._ram, _live._ram, Spc::SpcRamSize);
	spc._dsp->CopyPlaybackState(*_live._dsp);
	_phase = Phase::Ready;
	_commands.clear();
	_liveCycle = _target = spc._state.Cycle;
	_fraction = 0;
	_synchronize = false;
	_matchedSamples = 0;
}

void SnesTurboAudio::Queue(const Command& command)
{
	if(!_active || _synchronize) return;
	// Counter8 effects carry their own short sequence uploads. Replay
	// them without restarting the song. If a bulk transfer gets a full
	// counter cycle ahead, adopt the live SPC at the buffer boundary.
	if(_protocol == Protocol::Counter8) {
		if(_commands.size() >= 256) {
			_commands.clear();
			_synchronize = true;
			return;
		}
	} else if(_commands.size() >= 32) {
		_unsupported = true;
		return;
	}
	_commands.push_back(command);
}

void SnesTurboAudio::WriteChun(uint8_t mask, uint8_t value)
{
	const auto& state = _live._state;
	const uint8_t* args = state.NewCpuRegs + 1;
	const uint8_t ack = state.OutputReg[0];

	// A strobe toggles bit 0, including for command zero. Bit 7 of the
	// return port acknowledges the previous strobe. Other bits are status.
	if(!mask && !value && !state.NewCpuRegs[0]) return;
	if((value & 0x7E) || (value & 1) == (ack >> 7) || (mask != 2 && mask != 6 && mask != 0x0E)) {
		_unsupported = true;
		return;
	}

	if(value & 0x80) {
		if(!_triples || mask != 0x0E) {
			_unsupported = true;
			return;
		}
		if(_analyze && !_verified && _dataWords < 16) ++_dataWords;
		if(--_triples == 0) {
			_upload = false;
			_sawTransfer |= _dataWords >= 16;
			_synchronize = true;
		}
		return;
	}

	// An asset request can hit the SPC cache. Only bit 6 set in its
	// acknowledgement asks the CPU to follow with a byte count and data.
	if(_awaitLength) {
		_awaitLength = false;
		if(ack & 0x40) {
			if(mask != 6) {
				_unsupported = true;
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

void SnesTurboAudio::WriteCounter8(uint8_t mask, uint8_t value)
{
	const auto& state = _live._state;
	if(!CounterSignature(state)) return;
	if((mask != 0x0C && mask != 0x0E) || value != uint8_t(state.OutputReg[0] + 1)) {
		_dataWords = 0;
		_unsupported = true;
		return;
	}

	// Commands, parameter words and sample triples share one counter.
	// Validate a run of echoed packets, including a natural wrap to zero.
	if(_analyze && !_verified) {
		if(state.OutputReg[0] != _token) _dataWords = 0;
		_token = value;
		if(_dataWords < 16) ++_dataWords;
	}

	const auto* in = state.NewCpuRegs;
	Queue({ value, { in[1], in[2], in[3] }, false, 0, mask });
}

void SnesTurboAudio::WriteEcho7(uint8_t mask, uint8_t value)
{
	const auto& state = _live._state;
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
			_synchronize = true;
		} else if(!header && !data) {
			_unsupported = true;
		}
		return;
	}

	// Menu and battle effects can be single strobes, or carry two or
	// three arguments. The SPC clears its input latch without a CPU write.
	if(!value || (mask != 0 && mask != 6 && mask != 0x0E)) {
		_unsupported = true;
		return;
	}
	Queue({ value, { in[1], in[2], in[3] }, false, 0, mask });
}

void SnesTurboAudio::WriteSplitEcho(uint8_t port, uint8_t value)
{
	const auto& state = _live._state;
	if(state.RomEnabled) return;
	const auto* in = state.NewCpuRegs;
	const auto* out = state.OutputReg;

	// Kyuuyaku Megami Tensei requests the resident IPL-style loader
	// on port 3. The byte counter on port 0 wraps through zero, and
	// port 1 carries data rather than effects until the final header.
	// A restored state may already be streaming bytes to $2200.
	bool loader = out[1] == 0xBB && !out[2] && out[3] == 0x20 && in[2] == 0 && in[3] == 0x22;
	if(!_upload && ((port == 3 && value == 0x80) || loader)) {
		_upload = true;
		_uploadStart = state.Cycle;
		_written = _echoPending = _dataWords = 0;
	}
	if(_upload) {
		_lastWrite = state.Cycle;
		_wrote = true;
		if(port) {
			_written |= 1 << port;
			return;
		}
		if(out[1] == 0xBB && out[0] == in[0]) {
			if(_written == 2 && value == uint8_t(out[0] + 1) && _dataWords < 16) ++_dataWords;
			uint8_t end = uint8_t(out[0] + 4);
			if(_written == 0x0E && !in[1] && !in[2] && in[3] == 7 && value == (end ? end : 4)) {
				_sawTransfer |= _dataWords >= 16;
				_upload = false;
				_synchronize = true;
			}
		}
		_written = 0;
		return;
	}

	// Start/stop is latched on port 0. Retried writes of 01 are not
	// additional starts. Repeated cursor sounds alternate IDs on port 1.
	if(in[port] == value) return;
	_lastWrite = state.Cycle;
	_wrote = true;
	if(_analyze && !_verified && port == 1) _echoPending |= 2;
	Queue({ value, {}, false, port });
}

void SnesTurboAudio::WriteToggleEcho(uint8_t port, uint8_t value)
{
	const auto& state = _live._state;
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
				_synchronize = true;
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
		if(_analyze && !_verified) _echoPending |= 1 << port;
		Queue({ value, { 0, in[2], in[3] }, false, port, _written });
	}
	_written = 0;
}

void SnesTurboAudio::WriteDualEcho(uint8_t port, uint8_t value)
{
	const auto& state = _live._state;
	if(state.RomEnabled) return;
	// The resident loader uses IPL-style byte counters. F0 can occur
	// within the stream too. Only a zero written after DD EE returns
	// control to the sound driver; another F0 starts the next block.
	// A state restored mid-block can miss the initial F0 entirely.
	bool loading = state.OutputReg[1] == 0xBB && state.OutputReg[0] == state.NewCpuRegs[0];
	if(!_upload && !port && (value == 0xF0 || loading)) {
		_upload = true;
		_uploadStart = state.Cycle;
		_written = 0;
	}
	if(_upload) {
		_lastWrite = state.Cycle;
		_wrote = true;
		if(!port && !value && DualEchoReady(state)) {
			_upload = false;
			_synchronize = true;
			_sawTransfer = true;
		}
		return;
	}

	// The game writes zero to idle ports every frame and can repeat a
	// strobe until acknowledged. Neither changes the hardware latch or
	// interrupts an otherwise valid PCM comparison.
	const auto* in = state.NewCpuRegs;
	if(value == in[port]) return;
	_lastWrite = state.Cycle;
	_wrote = true;
	if(port >= 2) {
		_written |= 1 << port;
		return;
	}
	if(_analyze && !_verified && in[port] && in[port] == state.OutputReg[port] && _echoes < 2) ++_echoes;
	Queue({ value, { 0, in[2], in[3] }, false, port, _written });
	_written = 0;
}

void SnesTurboAudio::WriteInverted(uint8_t port, uint8_t value)
{
	const auto& state = _live._state;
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
			_synchronize = true;
		}
		_token = _upload ? value : 0;
		return;
	}

	// Each port has its own phase. Retrying a latched command is common
	// until the full byte comes back with bit 7 inverted. A changed phase
	// with the same low bits is a new sound (e.g. the next dialogue tick).
	if(in[port] == value) {
		if(!_verified && _analyze && out[port] == (value ^ 0x80) && _token != value) {
			if(_echoes < 2) ++_echoes;
			_token = value;
		}
		return;
	}
	Queue({ value, { 0, in[2], in[3] }, false, port, mask });
}

void SnesTurboAudio::WriteIkum(uint8_t port, uint8_t value)
{
	if(!_ikum || _synchronize || _unsupported) return;
	const auto& state = _live._state;
	if(!_verified) {
		// Replay at the original CPU clock for the PCM/RAM comparison.
		_player->CpuWriteRegister(port, value);
	}
	if(port) {
		_lastWrite = state.Cycle;
		_written |= 1 << port;
		return;
	}
	const auto mask = _written;
	_written = 0;
	const auto* in = state.NewCpuRegs;
	if(!_verified) {
		if(!_ikum->Match(value, mask, in)) _unsupported = true;
		else if((value & 0x7F) == 2 && _echoes < 16) ++_echoes;
		return;
	}

	// Main commands and data strobes share port 0. The sender at
	// C5:056A is distinct from its packed word/triple transfer loop.
	const auto& cpu = _live._console->GetCpu()->GetState();
	if(cpu.K != 0xC5 || cpu.PC != 0x056A) return;
	const auto id = value & 0x7F;
	if(id == 5) {
		// Preserve the tick's initial offset within the unscaled frame.
		_ikum->Volume(in[1], _target + (state.Cycle - _liveCycle));
	} else if(id == 7 && in[1] >= 8) {
		_ikum->Effect(_live._memoryManager->DebugGetWorkRam());
	} else if(id == 0 || (id == 1 && (in[1] != 0x80 || in[2] != 0x0D)) ||
		((id == 3 || id == 6) && in[1] < 8)) {
		// Adopt new songs/sample banks only after the first complete tick.
		_synchronize = true;
	}
}

void SnesTurboAudio::Write(uint8_t port, uint8_t value)
{
	const auto& state = _live._state;
	// Older builds could mistake the byte upload for EchoPort0. Allow
	// reclassification of that cache only when automatic analysis is on.
	if(_protocol == Protocol::Echo && _analyze && !state.RomEnabled) {
		// Sample the CC header, not the last 80 retry, which can precede
		// the AA BB response. A state load may instead start mid-stream.
		const auto* in = state.NewCpuRegs;
		const auto* out = state.OutputReg;
		bool loader = !port && out[1] == 0xBB && !out[2] && out[3] == 0x20 &&
			!in[2] && in[3] == 0x22 && ((value == 0xCC && out[0] == 0xAA && in[1] == 1) ||
				(out[0] == in[0] && value == uint8_t(out[0] + 1)));
		bool effect = port == 1 && value && value < 0x50 && value != in[1] &&
			in[0] == 1 && !in[2] && in[3] == 0x20 && SplitReady(state);
		if(loader || effect) {
			Stop();
			_protocol = Protocol::SplitEcho;
			_pending = {};
			_verified = _upload = _synchronize = _unsupported = _sawTransfer = false;
			_written = _echoPending = _echoes = _dataWords = 0;
		}
	}
	if(_protocol == Protocol::SplitEcho) {
		WriteSplitEcho(port, value);
		return;
	}
	if(_protocol == Protocol::Echo && !_verified && _analyze && !port && (value & 0x7F) == 5 &&
		IkumReady(state) && ((value ^ state.OutputReg[0]) & 0x80)) {
		const auto& cpu = _live._console->GetCpu()->GetState();
		if(cpu.K == 0xC5 && cpu.PC == 0x056A && cpu.D == 0x1F00 &&
			!memcmp(_live._memoryManager->DebugGetWorkRam() + 0x1FF0, "IKUM0507", 8)) {
			_protocol = Protocol::Ikum;
			_pending = {};
			_upload = _synchronize = _unsupported = false;
			_written = 0;
			Stop();
		}
	}
	if(_protocol == Protocol::Ikum) {
		WriteIkum(port, value);
		return;
	}
	if(_protocol == Protocol::Echo && _analyze && !_verified && !state.RomEnabled) {
		// A repeated effect alternates command ports. After a state load
		// the matching replies on both ports can identify the driver too.
		bool ready = !port && DualEchoReady(state) && (value == 0xF0 || !value);
		bool repeat = port == 1 && !value && state.NewCpuRegs[1] &&
			state.OutputReg[1] == state.NewCpuRegs[1] && state.OutputReg[0] == state.OutputReg[1] &&
			!state.NewCpuRegs[0] && state.OutputReg[3] == 1;
		bool toggle = port < 2 && (ToggleReady(state) || (!port && ToggleLoading(state))) &&
			((value ^ state.OutputReg[port]) & 0x80);
		if(ready || repeat || toggle) {
			_protocol = toggle ? Protocol::ToggleEcho : Protocol::DualEcho;
			_pending = {};
			_upload = _synchronize = _unsupported = false;
			_sawTransfer = ready;
			_written = _echoes = _dataWords = 0;
		}
	}
	if(_protocol == Protocol::DualEcho) {
		WriteDualEcho(port, value);
		return;
	}
	_lastWrite = state.Cycle;
	_wrote = true;
	if(_protocol == Protocol::ToggleEcho) {
		WriteToggleEcho(port, value);
		return;
	}
	// A cleared input latch and BB AA AA identify the loader handoff.
	// After a state load, a confirmed retry also identifies the driver.
	// Still require a transfer or distinct replies and the PCM/RAM check.
	if(_protocol == Protocol::Echo && _analyze && !_verified && !state.RomEnabled &&
		state.OutputReg[2] == 0xAA && state.OutputReg[3] == 0xAA &&
		((state.OutputReg[1] == 0xBB && !state.NewCpuRegs[0] && !state.NewCpuRegs[1]) ||
			(!port && value && state.NewCpuRegs[0] == value && state.OutputReg[0] == (value ^ 0x80)))) {
		_protocol = Protocol::InvertedEcho;
		_pending = {};
		_upload = _synchronize = _unsupported = _sawTransfer = false;
		_written = _token = _echoes = _dataWords = 0;
	}
	if(_protocol == Protocol::InvertedEcho) {
		WriteInverted(port, value);
		return;
	}
	if(port) {
		_written |= 1 << port;
		return;
	}
	const uint8_t ack = state.OutputReg[0];
	const uint8_t mask = _written;
	_written = 0;

	// Identify the counter protocol from the live reply and packet
	// shape, including when analysis starts after a state restore.
	if(_protocol == Protocol::Echo && _analyze && !_verified && CounterSignature(state) &&
		mask == 0x0E && value == uint8_t(ack + 1)) {
		_protocol = Protocol::Counter8;
		_pending = {};
		_upload = _synchronize = _unsupported = _sawTransfer = false;
		_dataWords = _echoes = 0;
		_token = ack;
	}
	if(_protocol == Protocol::Counter8) {
		WriteCounter8(mask, value);
		return;
	}

	// The resident driver identifies itself at IPL handoff. Match the
	// actual bidirectional signature, not a title or a CPU code address.
	bool handoff = !value && mask == 0x0E && !memcmp(state.NewCpuRegs, "Chun", 4) && !memcmp(state.OutputReg, "SOFT", 4);
	// A state loaded after boot still has the last two signature bytes.
	// Require the packet shape and phase, then verify subsequent replies.
	bool late = !_verified && _analyze && _protocol == Protocol::Echo && !state.RomEnabled &&
		mask == 0x0E && value <= 1 && value != (ack >> 7) && !memcmp(state.OutputReg + 2, "FT", 2);
	if(handoff || late) {
		if(!_verified) _protocol = Protocol::Chun;
		_pending = {};
		_upload = _synchronize = _unsupported = _awaitLength = _awaitAck = false;
		_triples = _dataWords = _echoes = 0;
		_sawTransfer = false;
		if(handoff) return;
	}
	if(_protocol == Protocol::Chun) {
		if(!state.RomEnabled) WriteChun(mask, value);
		return;
	}

	// The two echo families share word uploads. Distinguish the 7-bit
	// variant by its final acknowledged word and paired F0 terminator.
	// F0 alone is also a normal command, including on this driver.
	if(_protocol == Protocol::Echo7) {
		WriteEcho7(mask, value);
		return;
	}
	if(_analyze && !_verified && !state.RomEnabled && _upload && _dataWords >= 16 &&
		mask == 2 && value == 0xF0 && state.NewCpuRegs[1] == 0xF0 &&
		state.OutputReg[1] == 2 && ack < 0x80 && ack == _token && ack == state.NewCpuRegs[0]) {
		_protocol = Protocol::Echo7;
		_sawTransfer = true;
		_upload = false;
		_synchronize = true;
		_dataWords = 0;
		return;
	}

	// Music and sample transfers send consecutive word tokens. Token
	// zero can occur in the middle of the data, so require the explicit
	// port-1/port-0 release and an echo of the final token.
	bool word = mask == 0x0C && ack == _token && value == uint8_t(_token + 1);
	if(word && _analyze && !_verified && _dataWords < 32) ++_dataWords;
	if(!_upload && (word || (value && _pending.Id))) {
		_upload = true;
		_uploadStart = _lastWrite;
	}
	if(_upload) {
		if(!value && mask == 2 && !state.NewCpuRegs[1] && ack == _token) {
			_sawTransfer |= _dataWords >= 16;
			_dataWords = 0;
			_upload = false;
			_synchronize = true;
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
			_unsupported = true;
			return;
		}
		_pending.Id = value;
		_pending.ArgumentMask = mask;
		std::copy_n(state.NewCpuRegs + 1, 3, _pending.Args.begin());
	} else if(_pending.Id) {
		if(ack != _pending.Id || (mask && (mask != 2 || state.NewCpuRegs[1]))) {
			_unsupported = true;
		} else {
			if(_analyze && !_verified && _echoes < 2) ++_echoes;
			_pending.ClearArgument = mask == 2;
			Queue(_pending);
		}
		_pending = {};
	} else if(mask) {
		_unsupported = true;
	}
}

void SnesTurboAudio::Verify()
{
	// Verify playback at the original clock before accepting a
	// protocol. Compare both stereo channels and the resulting SPC RAM.
	if(_wrote || !_player) {
		Snapshot();
		return;
	}
	_liveCycle = _live._state.Cycle;
	_player->RunTo(_liveCycle);
	Dsp& dsp = *_player->_dsp;
	auto count = dsp.GetSampleCount();
	const auto* pcm = dsp.GetSamples();
	if(count != _live._dsp->GetSampleCount() || memcmp(pcm, _live._dsp->GetSamples(), count * sizeof(int16_t)) ||
		_player->_state.PC != _live._state.PC || memcmp(_live._ram, _player->_ram, Spc::SpcRamSize)) {
		Stop();
		return;
	}
	if(std::any_of(pcm, pcm + count, [](int16_t v) { return v != 0; })) _matchedSamples += count / 2;
	dsp.ResetOutput();
	if(_matchedSamples < Spc::SpcSampleRate / 4 || (_ikum && _echoes < 16)) return;
	_verified = true;
	NesTurboAudioSaveOptions options;
	options.ExpectedHash = &_generation;
	if(NesTurboAudioStorage(_hash).Save(Profile(_protocol), {}, options).empty()) {
		MessageManager::Log("[SNES Turbo] Could not save audio profile");
	} else {
		MessageManager::DisplayMessage("SNES Turbo", "Normal-speed audio profile ready");
	}
	Stop();
}

bool SnesTurboAudio::Advance(uint64_t target)
{
	// Commands are ordered, but each handshake runs at the player's
	// clock. Never overwrite a strobe before this SPC has consumed it.
	auto& spc = *_player;
	auto& state = spc._state;
	if(_ikum) return _ikum->Advance(state, target, [&](uint64_t at) { spc.RunTo(at); });
	auto setPort = [&](unsigned port, uint8_t value) {
		state.NewCpuRegs[port] = state.CpuRegs[port] = value;
	};
	while(state.Cycle < target && !_commands.empty()) {
		auto& cmd = _commands.front();
		if(_phase == Phase::Ready) {
			_phaseStart = state.Cycle;
			_phase = Phase::WaitIdle;
		}
		const bool inverted = _protocol == Protocol::InvertedEcho;
		const bool autoClear = _protocol == Protocol::Echo7;
		const bool chun = _protocol == Protocol::Chun;
		const bool counter = _protocol == Protocol::Counter8;
		const bool dual = _protocol == Protocol::DualEcho;
		const bool toggle = _protocol == Protocol::ToggleEcho;
		const bool split = _protocol == Protocol::SplitEcho;
		if(inverted || autoClear || counter || dual || toggle || split) {
			// A snapshot can still have a command in flight. Wait for the
			// previous counter echo or the Echo7 driver's cleared latch.
			if(_phase == Phase::WaitIdle && (!autoClear || !state.NewCpuRegs[0]) &&
				(!counter || cmd.Id == uint8_t(state.OutputReg[0] + 1)) &&
				(!split || state.OutputReg[cmd.Port] == state.NewCpuRegs[cmd.Port]) &&
				(!toggle || (ToggleReady(state) && state.OutputReg[cmd.Port] == state.NewCpuRegs[cmd.Port]))) {
				for(int i = 1; i <= 3; ++i) {
					if(cmd.ArgumentMask & (1 << i)) setPort(i, cmd.Args[i - 1]);
				}
				// DualEcho keeps the previous reply latched even after
				// release. Discard a stale match on the isolated SPC only.
				if(dual && cmd.Id && state.OutputReg[cmd.Port] == cmd.Id) state.OutputReg[cmd.Port] = 0;
				// Generate the edge from this SPC's own last reply.
				if(toggle) cmd.Id = (cmd.Id & 0x7F) | ((state.OutputReg[cmd.Port] ^ 0x80) & 0x80);
				setPort(cmd.Port, cmd.Id);
				_phase = Phase::Acknowledge;
			}
		} else if(_phase == Phase::WaitIdle && (!chun || ChunAcknowledged(state))) {
			// Chun polls can change the two phases independently. Generate
			// the next edge from the playback SPC's own acknowledgement.
			// Standalone Echo strobes must not overwrite the player's
			// argument latches with stale bytes from the live SPC.
			if(chun || cmd.ArgumentMask) {
				for(int i = 0; i < 3; ++i) setPort(i + 1, cmd.Args[i]);
			}
			setPort(0, chun ? (state.OutputReg[0] >> 7) ^ 1 : cmd.Id);
			_phase = Phase::Acknowledge;
		}
		if(_protocol == Protocol::Echo && _phase == Phase::Acknowledge && state.OutputReg[0] == cmd.Id) {
			if(cmd.ClearArgument) setPort(1, 0);
			setPort(0, 0);
			_phase = Phase::Release;
		}
		if((dual && (!cmd.Id || state.OutputReg[cmd.Port] == cmd.Id)) ||
			((counter || toggle || split) && _phase == Phase::Acknowledge && state.OutputReg[cmd.Port] == cmd.Id) ||
			(autoClear && _phase == Phase::Acknowledge && !state.NewCpuRegs[0]) ||
			(inverted && state.OutputReg[cmd.Port] == (cmd.Id ^ 0x80)) ||
			(chun && _phase == Phase::Acknowledge && ChunAcknowledged(state)) ||
			(_phase == Phase::Release && !state.OutputReg[0])) {
			_commands.pop_front();
			_phase = Phase::Ready;
			continue;
		}
		if(state.Cycle - _phaseStart > CommandTimeout || state.StopState != SnesCpuStopState::Running) return false;
		spc.RunTo(std::min(target, state.Cycle + 16));
	}
	spc.RunTo(target);
	return state.StopState == SnesCpuStopState::Running;
}

Dsp* SnesTurboAudio::FinishBuffer()
{
	auto* native = _live._dsp.get();
	uint64_t now = _live._state.Cycle;
	if(_echoPending && (_protocol == Protocol::SplitEcho ? SplitReady(_live._state) : ToggleReady(_live._state))) {
		for(int port = 0; port < 2; ++port) {
			if((_echoPending & (1 << port)) && _live._state.OutputReg[port] == _live._state.NewCpuRegs[port]) {
				_echoPending &= ~(1 << port);
				if(_echoes < 2) ++_echoes;
			}
		}
	}
	if(_protocol == Protocol::Counter8 && !_verified) {
		_sawTransfer = _dataWords >= 16 && _live._state.OutputReg[0] == _token;
	}
	if(_protocol == Protocol::Chun && ChunAcknowledged(_live._state)) {
		if(_awaitAck && _analyze && !_verified && _echoes < 2) ++_echoes;
		_awaitAck = false;
		if(!(_live._state.OutputReg[0] & 0x40)) _awaitLength = false;
	}
	if((_upload && now - _uploadStart > UploadTimeout) ||
		((_pending.Id || _written || _upload || _awaitLength || _awaitAck) && now - _lastWrite > CommandTimeout)) {
		_pending = {};
		_written = _token = _dataWords = _triples = 0;
		_awaitLength = _awaitAck = false;
		_upload = false;
		_unsupported = true;
	}
	if(_unsupported || !_live._enabled || !DriverReady() ||
		(_player && (now < _liveCycle || now - _liveCycle > 100000))) {
		_unsupported = false;
		Stop();
	} else if(_active) {
		uint64_t elapsed = (now - _liveCycle) * 100 + _fraction;
		_liveCycle = now;
		_target += elapsed / _speed;
		_fraction = elapsed % _speed;
		if(Advance(_target)) {
			// Finish this buffer with the old song. At the transfer boundary
			// adopt the new instruments and driver for the next buffer.
			if(_synchronize && (_protocol != Protocol::Ikum || IkumReady(_live._state)) &&
				(_protocol != Protocol::SplitEcho || SplitReady(_live._state)) &&
				(_protocol == Protocol::Echo || (!_upload && !_awaitLength && !_written))) Snapshot();
			_wrote = false;
			return _player->_dsp.get();
		}
		Stop();
	} else if(!_verified && _analyze && _protocol == Protocol::Ikum) {
		if(IkumReady(_live._state)) Verify();
		else Stop();
	} else if(!_verified && _analyze && !_upload && !_awaitLength && !_awaitAck && !_pending.Id && !_written &&
		!_echoPending && (_sawTransfer || _echoes >= 2) &&
		(_protocol != Protocol::SplitEcho || SplitReady(_live._state)) &&
		(_echoes || (_protocol != Protocol::InvertedEcho && _protocol != Protocol::DualEcho))) {
		Verify();
	} else if(_player) {
		// Do not compare across an incomplete command or upload.
		Stop();
	}
	_wrote = false;
	return native;
}
