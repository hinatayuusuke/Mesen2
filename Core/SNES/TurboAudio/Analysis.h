#pragma once
#include "Echo.h"
#include "RingPort.h"
#include "PageLoader.h"
#include "StoryEcho.h"
#include "BlockPhase.h"
#include "FourLatch.h"
#include "StreamReply.h"
#include "ResidentEcho.h"
#include "TwinStrobe.h"
#include "InverseWord.h"
#include "Countdown.h"
#include "MusicLatch.h"
#include "FrameEcho.h"
#include "ReplyStrobe.h"
#include "AutoClear.h"
#include "PacketCounter.h"
#include "EchoE0.h"
#include "ByteEcho.h"
#include "Echo7.h"
#include "Chun.h"
#include "InvertedEcho.h"
#include "Counter8.h"
#include "DualEcho.h"
#include "ToggleEcho.h"
#include "Ikum.h"
#include "SplitEcho.h"

namespace SnesAudio
{
struct Entry
{
	Protocol Kind;
	const char* Profile;
	std::unique_ptr<Driver> (*Create)();
	bool (*Detect)(const Signal&);
};

template<class T>
constexpr Entry Register(Protocol kind, bool (*detect)(const Signal&) = nullptr)
{
	return { kind, T::Profile, []() -> std::unique_ptr<Driver> { return std::make_unique<T>(); }, detect };
}

// Preserve the original on-disk names. Echo is the generic decoder;
// Echo7 is distinguished by a sequenced transfer, not a single write.
inline constexpr Entry Drivers[] = {
	Register<Countdown>(Protocol::Countdown, Countdown::Detect),
	Register<MusicLatch>(Protocol::MusicLatch, MusicLatch::Detect),
	Register<FrameEcho>(Protocol::FrameEcho, FrameEcho::Detect),
	Register<ReplyStrobe>(Protocol::ReplyStrobe, ReplyStrobe::Detect),
	Register<ResidentEcho>(Protocol::ResidentEcho, ResidentEcho::Detect),
	Register<TwinStrobe>(Protocol::TwinStrobe, TwinStrobe::Detect),
	Register<InverseWord>(Protocol::InverseWord, InverseWord::Detect),
	Register<StreamReply>(Protocol::StreamReply, StreamReply::Detect),
	Register<StoryEcho>(Protocol::StoryEcho, StoryEcho::Detect),
	Register<BlockPhase>(Protocol::BlockPhase, BlockPhase::Detect),
	Register<FourLatch>(Protocol::FourLatch, FourLatch::Detect),
	Register<RingPort>(Protocol::RingPort, RingPort::Detect),
	Register<PageLoader>(Protocol::PageLoader, PageLoader::Detect),
	Register<ByteEcho>(Protocol::ByteEcho),
	Register<EchoE0>(Protocol::EchoE0, EchoE0::Detect),
	Register<PacketCounter>(Protocol::PacketCounter, PacketCounter::Detect),
	Register<RotatingClear>(Protocol::RotatingClear, RotatingClear::Detect),
	Register<AlternatingClear>(Protocol::AlternatingClear, AlternatingClear::Detect),
	Register<SplitEcho>(Protocol::SplitEcho, SplitEcho::Detect),
	Register<Ikum>(Protocol::Ikum, Ikum::Detect),
	Register<DualEcho>(Protocol::DualEcho, DualEcho::Detect),
	Register<ToggleEcho>(Protocol::ToggleEcho, ToggleEcho::Detect),
	Register<InvertedEcho>(Protocol::InvertedEcho, InvertedEcho::Detect),
	Register<Counter8>(Protocol::Counter8, Counter8::Detect),
	Register<Chun>(Protocol::Chun, Chun::Detect),
	Register<Echo7>(Protocol::Echo7),
	Register<Echo>(Protocol::Echo)
};
static_assert(std::size(Drivers) == static_cast<size_t>(Protocol::Count));

inline const Entry& Lookup(Protocol kind)
{
	for(const auto& entry : Drivers) if(entry.Kind == kind) return entry;
	throw std::logic_error("Invalid SNES audio protocol");
}

class Analysis
{
	// The probe has its own packet state. A plausible signature alone
	// must never stop the player or overwrite an existing ZIP.
	std::unique_ptr<Driver> _probe;
	uint8_t _mask = 0;
	uint8_t _token = 0;
	unsigned _words = 0;
	unsigned _bytes = 0;
	bool _confirmed = false;
	unsigned _retries = 0;
	static constexpr unsigned RetryLimit = 3;

public:
	// Keep the port mask when an option changes mid-packet.
	void Restart()
	{
		_probe.reset();
		_retries = _bytes = _words = _token = 0;
		_confirmed = false;
	}

	bool Exhausted() const { return _retries >= RetryLimit; }

	void ResetProbe()
	{
		_probe.reset();
		_confirmed = false;
		_bytes = _words = _token = _mask = 0;
	}

	void Reject()
	{
		ResetProbe();
		if(!Exhausted()) ++_retries;
	}

	Signal Observe(const SpcState& state, uint8_t port, uint8_t value, bool sender, bool analyze, Protocol current)
	{
		if(port) _mask |= 1 << port;
		Signal input { state, port, value, _mask, sender };
		if(!port) _mask = 0;
		if(!analyze || Exhausted()) return input;

		const Entry* signature = nullptr;
		for(const Entry& entry : Drivers) {
			if(entry.Detect && entry.Detect(input)) {
				signature = &entry;
				break;
			}
		}
		if(!port) {
			auto ack = state.OutputReg[0];
			if(!signature && Echo7::Terminator(input, _words) && ack == _token) {
				signature = &Lookup(Protocol::Echo7);
			}
			bool byte = !state.RomEnabled && input.Mask == 4 && ack == _token &&
				state.NewCpuRegs[0] == ack && value == uint8_t(ack + 1);
			_bytes = byte ? std::min(16u, _bytes + 1) : 0;
			if(!signature && _bytes == 16) signature = &Lookup(Protocol::ByteEcho);
			bool word = !state.RomEnabled && input.Mask == 0x0C && ack == _token && value == uint8_t(ack + 1);
			_words = word ? std::min(16u, _words + 1) : 0;
			_token = value;
		}
		if(signature && signature->Kind == current) {
			_confirmed = true;
			_probe.reset();
			return input;
		}
		if(signature && (!_probe || _probe->Kind != signature->Kind)) _probe = signature->Create();
		if(!_probe && current != Protocol::Echo && !state.RomEnabled) _probe = std::make_unique<Echo>();
		if(_probe) {
			if(signature && signature->Kind == Protocol::Echo7) {
				static_cast<Echo7&>(*_probe).ConfirmTransfer();
			} else {
				_probe->Write(input);
			}
		}
		return input;
	}

	// Only a fully observed alternative may displace a cached decoder.
	// A generic match cannot override a confirmed specific signature.
	bool Prefer(const Driver& candidate, const Driver& current, const SpcState& s) const
	{
		if(current.Invalid || !current.Ready(s)) return true;
		if(current.Kind == Protocol::Echo) return candidate.Kind != Protocol::Echo;
		return !_confirmed && (!current.Evidence() || !current.Boundary(s));
	}

	std::unique_ptr<Driver> Candidate(const SpcState& s, uint64_t commandLimit, uint64_t uploadLimit)
	{
		if(!_probe) return {};
		_probe->EndFrame(s);
		if(_probe->Invalid || _probe->TimedOut(s.Cycle, commandLimit, uploadLimit)) {
			_probe.reset();
		} else if(_probe->CanVerify(s)) {
			return std::move(_probe);
		}
		return {};
	}
};
}
