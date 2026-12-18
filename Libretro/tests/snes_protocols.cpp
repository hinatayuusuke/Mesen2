// Standalone port traces. No commercial ROM or frontend required.
#include "SNES/TurboAudio/Analysis.h"
#include <set>

using namespace SnesAudio;

static void require(bool ok, const char* what)
{
	if(!ok) throw std::runtime_error(what);
}

struct Trace
{
	Analysis Scanner;
	SpcState S = {};
	Protocol Current = Protocol::Count;
	bool Auto = true;
	bool Sender = false;

	void write(uint8_t port, uint8_t value)
	{
		S.Cycle += 10;
		Scanner.Observe(S, port, value, Sender, Auto, Current);
		S.NewCpuRegs[port] = value;
	}

	std::unique_ptr<Driver> finish() { return Scanner.Candidate(S, 1000, 8000); }

	void expect(Protocol kind)
	{
		auto driver = finish();
		require(driver && driver->Kind == kind, Lookup(kind).Profile);
	}

	void words(unsigned count, bool seven)
	{
		for(unsigned i = 1; i <= count; ++i) {
			write(2, 0x30);
			write(3, 0x10);
			write(0, i);
			S.OutputReg[0] = i;
		}
		S.OutputReg[1] = seven ? 2 : 0;
		write(1, seven ? 0xF0 : 0);
		write(0, seven ? 0xF0 : 0);
	}

	void effect(uint8_t value)
	{
		write(1, value);
		S.OutputReg[1] = value;
	}
};

static void detect()
{
	std::set<std::string> profiles;
	for(const auto& entry : Drivers) {
		require(entry.Create()->Kind == entry.Kind && profiles.insert(entry.Profile).second, "registry");
	}
	Trace shortLoad;
	shortLoad.words(15, false);
	require(!shortLoad.finish(), "accepted short upload");
	Trace echo;
	echo.words(16, false);
	echo.expect(Protocol::Echo);
	Trace echo7;
	echo7.words(16, true);
	echo7.expect(Protocol::Echo7);
	Trace unrelated;
	unrelated.words(1, true);
	require(!unrelated.finish(), "F0 alone is not Echo7");

	Trace bytes;
	for(unsigned i = 1; i <= 20; ++i) {
		bytes.write(2, 7);
		bytes.write(0, i);
		bytes.S.OutputReg[0] = i;
	}
	require(!bytes.finish(), "unfinished byte loader");
	bytes.write(1, 0);
	bytes.write(0, 21);
	bytes.S.OutputReg[0] = 21;
	bytes.write(1, 0);
	bytes.write(0, 0);
	bytes.write(1, 0);
	bytes.expect(Protocol::ByteEcho);

	Trace late;
	late.S.OutputReg[0] = late.S.NewCpuRegs[0] = 0x6C;
	late.write(1, 0xE0);
	late.write(0, 0xE0);
	require(!late.finish(), "E0 without EE");
	late.S.NewCpuRegs[0] = 0x6C;
	late.S.OutputReg[1] = 0xEE;
	late.write(1, 0xE0);
	late.write(0, 0xE0);
	late.expect(Protocol::EchoE0);

	// The SPC clears the low word and advances its own counter. A
	// header alone, or a skipped acknowledgement, must not classify.
	for(bool skip : {false, true}) {
		Trace packets;
		auto& s = packets.S;
		memcpy(s.OutputReg, "\x19\x67\x07\x04", 4);
		auto packet = [&](uint8_t op) {
			packets.write(2, 0);
			packets.write(3, 0);
			packets.write(0, op);
			packets.write(1, 0);
			s.NewCpuRegs[0] = 0;
			s.OutputReg[0] = op == 7 ? 1 : uint8_t(s.OutputReg[0] + 1);
			s.OutputReg[1] = 0;
		};
		packet(7);
		packet(1);
		require(!packets.finish(), "header alone");
		for(int i = 0; i < 16; ++i) packet(3);
		if(skip) ++s.OutputReg[0];
		packet(4);
		if(skip) require(!packets.finish(), "packet counter gap");
		else packets.expect(Protocol::PacketCounter);
	}

	Trace rotating;
	rotating.S.OutputReg[1] = 0xEE;
	rotating.write(0, 0xAF);
	rotating.write(1, 0);
	rotating.S.OutputReg[1] = 0;
	for(int i = 0; i < 16; ++i) {
		rotating.S.OutputReg[0] = i;
		rotating.write(2, 0xFF);
		rotating.write(3, 0);
		rotating.write(0, i);
		rotating.write(1, 0);
	}
	require(!rotating.finish(), "missing zero word");
	rotating.write(0, 0);
	rotating.write(1, 0);
	rotating.expect(Protocol::RotatingClear);

	for(bool valid : {false, true}) {
		Trace alternating;
		auto& s = alternating.S;
		s.OutputReg[1] = 0xEE;
		s.OutputReg[2] = 0xFF;
		for(int i = 0; i <= 16; ++i) {
			alternating.write(2, 0xAA);
			alternating.write(3, 0xBB);
			uint8_t token = valid && (i & 1) ? 2 : 1;
			alternating.write(0, token);
			s.OutputReg[0] = token;
			s.OutputReg[1] = 0;
			s.NewCpuRegs[0] = 0;
		}
		s.OutputReg[2] = 0x78;
		s.OutputReg[3] = 0x9A;
		alternating.write(0, 0x8B);
		if(valid) alternating.expect(Protocol::AlternatingClear);
		else require(!alternating.finish(), "missing alternating replies");
	}

	Trace countdown;
	countdown.S.OutputReg[0] = 0x3F;
	countdown.write(1, 1);
	for(int n = 16; n; --n) {
		countdown.write(2, 0);
		countdown.write(3, 0);
		countdown.write(0, n);
		countdown.S.OutputReg[1] = n;
	}
	require(!countdown.finish(), "missing countdown release");
	countdown.write(0, 0);
	countdown.expect(Protocol::Countdown);

	Trace latch;
	memcpy(latch.S.OutputReg, "\xAA\xBB\x0A", 3);
	latch.write(2, 0);
	latch.write(3, 0x20);
	latch.write(1, 1);
	latch.write(0, 0xCC);
	for(int n = 0; n < 17; ++n) {
		latch.S.OutputReg[0] = latch.S.NewCpuRegs[0];
		latch.write(0, n);
		latch.write(1, 2);
	}
	latch.S.OutputReg[1] = latch.S.NewCpuRegs[0] = 0;
	latch.write(0, 1);
	latch.expect(Protocol::MusicLatch);

	Trace frame;
	memcpy(frame.S.OutputReg, "\x01\x02\x03", 3);
	frame.write(1, 0);
	frame.write(2, 0);
	frame.write(0, 2);
	frame.write(3, 1);
	frame.S.OutputReg[1] = 3;
	for(int n = 3; n < 19; ++n) {
		frame.S.OutputReg[0] = n - 1;
		frame.write(0, n);
		frame.write(2, n);
		frame.write(1, 0);
		frame.write(3, 0);
	}
	memcpy(frame.S.OutputReg, "\x00\x02\x03", 3);
	for(int p = 0; p < 4; ++p) frame.write(p, p == 3);
	frame.expect(Protocol::FrameEcho);

	Trace ticket;
	memcpy(ticket.S.OutputReg, "\xFF\xFF\xFF\x01", 4);
	ticket.write(0, 0xFE);
	ticket.write(1, 0);
	ticket.write(2, 0);
	ticket.write(3, 1);
	for(int n = 0; n < 17; ++n) {
		ticket.S.OutputReg[0] = ticket.S.NewCpuRegs[0];
		ticket.write(0, n);
	}
	ticket.S.OutputReg[0] = 0xFF;
	ticket.write(0, 1);
	ticket.write(3, 1);
	ticket.expect(Protocol::ReplyStrobe);

	Trace resident;
	memcpy(resident.S.OutputReg, "\xAA\xBB", 2);
	resident.S.NewCpuRegs[1] = 0xFF;
	require(!ResidentEcho::Detect({resident.S, 0, 0xCC, 14, false}), "mistook Momotarou for Elnard");
	resident.write(0, 0xFF);
	resident.write(1, 0xFF);
	resident.write(2, 0);
	resident.write(3, 0x3C);
	resident.write(0, 0xCC);
	for(int i = 0; i < 17; ++i) {
		resident.write(1, i);
		resident.write(0, i);
		resident.S.OutputReg[0] = i;
	}
	resident.write(1, 0);
	resident.write(2, 0);
	resident.write(3, 0);
	resident.write(0, 18);
	resident.expect(Protocol::ResidentEcho);

	Trace twins;
	twins.S.RomEnabled = true;
	twins.S.OutputReg[2] = 0xCD;
	twins.S.OutputReg[3] = 0xEF;
	for(int i = 0; i < 2; ++i) {
		twins.write(2, 4);
		twins.write(3, 4);
		twins.write(2, 0);
		twins.write(3, 0);
	}
	twins.expect(Protocol::TwinStrobe);

	Trace inverse;
	memcpy(inverse.S.OutputReg, "\x80\x00\x65\x87", 4);
	for(int i = 0; i < 16; ++i) {
		inverse.write(2, 1);
		if(i) inverse.write(3, 5);
		inverse.write(0, 0x80);
		inverse.write(0, 0);
	}
	inverse.S.Cycle += 35000;
	auto complete = inverse.Scanner.Candidate(inverse.S, 680000, 8000000);
	require(complete && complete->Kind == Protocol::InverseWord, "inverse word loader");

	// Lennus II and Mystic Ark have a rolling port-1 counter. At EE
	// a zero payload must not be mistaken for an Atlus length header.
	Trace stream;
	for(unsigned i = 1; i <= 260; ++i) {
		stream.S.OutputReg[1] = uint8_t(i);
		stream.S.NewCpuRegs[0] = stream.S.NewCpuRegs[1] = 0;
		stream.write(2, 0);
		stream.write(3, 0);
		stream.write(0, i == 1 ? 0xE0 : 0xFF);
		stream.write(1, 0);
	}
	stream.S.NewCpuRegs[0] = 0;
	stream.S.Cycle += 35000;
	auto streamDriver = stream.Scanner.Candidate(stream.S, 680000, 8000000);
	require(streamDriver && streamDriver->Kind == Protocol::StreamReply, "stream counter crossed EE");

	// Live A Live changes mode using FC with a single argument.
	Echo7 mode;
	SpcState ports = {};
	ports.NewCpuRegs[1] = 7;
	mode.Write({ports, 0, 0xFC, 2, false});
	require(!mode.Invalid, "short mode change");
	mode.Write({ports, 0, 0x18, 2, false});
	require(mode.Invalid, "accepted incomplete effect");

	// Metal Max Returns finishes a transfer while output 1 still says BB.
	DualEcho early;
	memcpy(ports.OutputReg, "\x00\x00\xDD\xEE", 4);
	early.Write({ports, 0, 0xF0, 0, false});
	ports.NewCpuRegs[0] = 0xFF;
	ports.OutputReg[1] = 0xBB;
	early.Write({ports, 0, 0, 0, false});
	require(early.Synchronize && early.CanSync(ports), "early dual handoff");

	// B6 carries arbitrary payload bytes, including the E2 IPL command.
	Trace story;
	story.S.OutputReg[0] = 0x34;
	story.S.OutputReg[2] = 0xB6;
	for(int i = 1; i <= 16; ++i) {
		story.write(3, 0xE2);
		story.write(1, i);
		story.S.OutputReg[1] = i;
	}
	require(!story.finish(), "unreleased B6 stream");
	story.write(1, 0);
	story.write(2, 0);
	story.expect(Protocol::StoryEcho);

	Trace phase;
	phase.write(0, 8);
	phase.S.OutputReg[1] = 8;
	for(int i = 0; i < 16; ++i) {
		phase.write(2, 0);
		phase.write(3, 1);
		phase.S.OutputReg[0] = (i & 1) ? 0x81 : 1;
		phase.write(0, phase.S.OutputReg[0]);
	}
	phase.write(0, 0);
	require(!phase.finish(), "block boundary mistaken for song end");
	phase.S.OutputReg[0] = 0x82;
	phase.write(0, 0x80);
	phase.expect(Protocol::BlockPhase);

	Trace latch4;
	latch4.S.OutputReg[0] = 0x80;
	for(int i = 1; i <= 3; ++i) latch4.write(i, 0);
	latch4.write(0, 1);
	latch4.S.OutputReg[0] = 1;
	latch4.write(0, 0);
	for(int i = 0; i < 300; ++i) latch4.write(1, 0);
	require(!latch4.finish(), "idle refresh counted as command");
	latch4.write(2, 11);
	latch4.S.OutputReg[2] = 11;
	latch4.write(2, 0);
	latch4.expect(Protocol::FourLatch);

	// The high reply bit flips during an Otogirisou upload. Counting
	// identical data strobes must not be sufficient to identify a ring.
	for(bool cycle : {false, true}) {
		Trace ring;
		for(int i = 0; i < 18; ++i) {
			uint8_t port = cycle ? i % 3 + 1 : 1;
			ring.S.OutputReg[0] = port % 3 + 1;
			ring.S.OutputReg[1] = i < 9 ? 0xC0 : 0x40;
			ring.write(port, i);
			ring.write(0, port);
		}
		ring.S.Cycle += 35000;
		auto found = ring.Scanner.Candidate(ring.S, 680000, 8000000);
		if(cycle) require(found && found->Kind == Protocol::RingPort, "rotating sound ports");
		else require(!found, "constant port accepted as ring");
	}

	for(uint8_t skip : {3, 4}) {
		Trace pages;
		memcpy(pages.S.OutputReg, "\xAA\xBB", 2);
		pages.write(0, 0xFF);
		pages.write(1, 1);
		pages.write(2, 0);
		pages.write(3, skip == 3 ? 0x18 : 0x1C);
		pages.write(0, 0xCC);
		for(int i = 0; i <= 16; ++i) {
			pages.write(1, 1);
			pages.write(0, i);
			pages.S.OutputReg[0] = i;
		}
		pages.write(1, 0);
		pages.write(0, 16 + skip);
		require(!pages.finish(), "missing page release");
		pages.S.OutputReg[0] = 16 + skip;
		pages.write(0, 0);
		pages.expect(Protocol::PageLoader);
	}

	SpcState pino = {};
	pino.OutputReg[1] = 4;
	require(!StreamReply::Detect({pino, 0, 0xE0, 12, false}), "unrelated counter four");
	pino.NewCpuRegs[3] = 0x14;
	require(StreamReply::Detect({pino, 0, 0xE0, 12, false}), "Wonder Project J header");

	Trace chun;
	memcpy(chun.S.OutputReg, "SOFT", 4);
	memcpy(chun.S.NewCpuRegs, "Chun", 4);
	chun.write(1, 'h');
	chun.write(2, 'u');
	chun.write(3, 'n');
	chun.write(0, 0);
	for(int i = 0; i < 2; ++i) {
		chun.write(1, 4);
		chun.write(0, 1 - i);
		chun.S.OutputReg[0] = i ? 0 : 0x80;
		if(!i) require(!chun.finish(), "single Chun command");
	}
	chun.expect(Protocol::Chun);

	Trace counter;
	counter.S.RomEnabled = true;
	counter.S.OutputReg[2] = 0x61;
	counter.S.OutputReg[3] = 0x74;
	counter.S.OutputReg[0] = 0xF0;
	for(int i = 0; i < 16; ++i) {
		counter.write(1, 2);
		counter.write(2, 3);
		counter.write(3, 4);
		counter.write(0, uint8_t(0xF1 + i));
		if(i == 15) require(!counter.finish(), "unacknowledged counter wrap");
		counter.S.OutputReg[0] = counter.S.NewCpuRegs[0];
	}
	counter.expect(Protocol::Counter8);

	Trace inverted;
	inverted.S.OutputReg[2] = inverted.S.OutputReg[3] = 0xAA;
	for(uint8_t id : {0x82, 0x02}) {
		inverted.write(0, id);
		inverted.S.OutputReg[0] = id ^ 0x80;
		inverted.write(0, id);
		if(id == 0x82) {
			inverted.write(0, id);
			require(!inverted.finish(), "counted retry twice");
		}
	}
	inverted.expect(Protocol::InvertedEcho);

	Trace dual;
	dual.S.OutputReg[2] = 0xDD;
	dual.S.OutputReg[3] = 0xEE;
	dual.write(0, 0xF0);
	dual.write(0, 0);
	require(!dual.finish(), "idle zero is not a sound");
	dual.write(1, 7);
	dual.S.OutputReg[1] = 7;
	dual.write(1, 0);
	dual.expect(Protocol::DualEcho);

	Trace toggle;
	toggle.S.OutputReg[2] = 0x68;
	toggle.S.OutputReg[3] = 9;
	toggle.effect(0x80);
	require(!toggle.finish(), "single toggle");
	toggle.effect(0);
	toggle.expect(Protocol::ToggleEcho);

	Trace ikum;
	ikum.S.RomEnabled = true;
	ikum.S.OutputReg[1] = 0xBB;
	ikum.S.NewCpuRegs[0] = ikum.S.OutputReg[0] = 2;
	ikum.write(0, 0x85);
	ikum.S.NewCpuRegs[0] = 2;
	require(!ikum.finish(), "missing IKUM sender");
	ikum.Sender = true;
	ikum.write(0, 0x85);
	ikum.write(0, 2);
	auto cpu = ikum.finish();
	require(cpu && cpu->Kind == Protocol::Ikum && !cpu->Matched(), "IKUM needs sequencer evidence");
}

// Verify the isolated sender as well as the passive classifier.
static void playback()
{
	SpcState s = {};
	SpcState player = {};
	// The player starts after a poll, with the clear still pending.
	// Sending immediately would lose the sound, even with an empty latch.
	for(auto kind : {Protocol::RotatingClear, Protocol::AlternatingClear}) {
		auto driver = Lookup(kind).Create();
		driver->Playing = true;
		uint8_t port = kind == Protocol::RotatingClear ? 2 : 0;
		driver->Write({s, port, 2, 0, false});
		SpcState receiver = {};
		receiver.OutputReg[0] = 0xFF;
		bool received = false;
		require(driver->Advance(receiver, 100, 80, [&](uint64_t at) {
			if(at <= 16) require(!receiver.NewCpuRegs[port], "sound sent before clear");
			if(receiver.NewCpuRegs[port] == 2) received = true;
			receiver.OutputReg[0] = 0;
			receiver.NewCpuRegs[port] = receiver.CpuRegs[port] = 0;
			receiver.Cycle = at;
		}) && received, "missing effect after player counter wrap");
	}

	ToggleEcho toggle;
	toggle.Playing = true;
	s.OutputReg[2] = player.OutputReg[2] = 0x68;
	s.OutputReg[3] = player.OutputReg[3] = 9;
	toggle.Write({s, 1, 0x80, 2, false});
	s.OutputReg[1] = s.NewCpuRegs[1] = 0x80;
	toggle.Write({s, 1, 0, 2, false});
	std::vector<uint8_t> played;
	require(toggle.Advance(player, 100, 40, [&](uint64_t at) {
		if(player.OutputReg[1] != player.NewCpuRegs[1]) {
			played.push_back(player.NewCpuRegs[1]);
			player.OutputReg[1] = player.NewCpuRegs[1];
		}
		player.Cycle = at;
	}), "toggle handshake");
	require(played == std::vector<uint8_t>({ 0x80, 0 }), "zero-valued effect dropped");

	SplitEcho split;
	split.Playing = true;
	s = {};
	player = {};
	split.Write({s, 0, 1, 0, false});
	s.NewCpuRegs[0] = 1;
	split.Write({s, 0, 1, 0, false});
	split.Write({s, 1, 0x1C, 2, false});
	unsigned sends = 0;
	require(split.Advance(player, 100, 40, [&](uint64_t at) {
		if(at < 100) ++sends;
		memcpy(player.OutputReg, player.NewCpuRegs, 4);
		player.Cycle = at;
	}), "split port acknowledgement");
	require(sends == 2 && player.OutputReg[1] == 0x1C, "split command retry");

	// A sequence crossing FF -> 00 must not accidentally end a load.
	Trace stream;
	stream.S.OutputReg[0] = 0xAA;
	stream.S.OutputReg[1] = 0xBB;
	stream.S.OutputReg[3] = 0x20;
	stream.write(2, 0);
	stream.write(3, 0x22);
	stream.write(1, 1);
	stream.write(0, 0xCC);
	stream.S.OutputReg[0] = 0xCC;
	for(unsigned i = 0; i <= 256; ++i) {
		stream.write(0, uint8_t(i));
		stream.write(1, 7);
		stream.S.OutputReg[0] = uint8_t(i);
	}
	require(!stream.finish(), "zero ended transfer");
	stream.write(2, 0);
	stream.write(3, 7);
	stream.write(1, 0);
	stream.write(0, 4);
	require(!stream.finish(), "unacknowledged song restart");
	stream.write(3, 0x20);
	stream.write(0, 1);
	stream.S.OutputReg[0] = 1;
	stream.S.OutputReg[1] = 0;
	stream.expect(Protocol::SplitEcho);
}

static void recovery()
{
	Trace stale;
	stale.Current = Protocol::Echo;
	stale.S.NewCpuRegs[3] = stale.S.OutputReg[3] = 0x20;
	stale.S.NewCpuRegs[0] = stale.S.OutputReg[0] = 1;
	stale.Auto = false;
	stale.effect(0x1C);
	stale.effect(0x44);
	require(!stale.finish(), "read-only mode learned a profile");
	stale.Auto = true;
	for(int attempt = 0; attempt < 4; ++attempt) {
		stale.effect(0x1C);
		require(!stale.finish(), "one reply replaced a cache");
		stale.effect(0x44);
		auto candidate = stale.finish();
		if(attempt < 3) {
			require(candidate && candidate->Kind == Protocol::SplitEcho &&
				stale.Scanner.Prefer(*candidate, Echo(), stale.S), "cached Echo not corrected");
			stale.Scanner.Reject();
		} else require(!candidate && stale.Scanner.Exhausted(), "unbounded reanalysis");
	}
	stale.Scanner.Restart();
	require(!stale.Scanner.Exhausted(), "analysis not reset");

	SpcState s = {};
	SplitEcho loader;
	loader.Write({s, 3, 0x80, 8, false});
	require(!loader.CanVerify(s) && loader.TimedOut(4100, 5000, 4000), "stuck upload");
	ToggleEcho pending;
	s.OutputReg[2] = 0x68;
	s.OutputReg[3] = 9;
	pending.Write({s, 1, 0x80, 2, false});
	s.NewCpuRegs[1] = 0x80;
	pending.EndFrame(s);
	require(pending.TimedOut(1100, 1000, 4000), "missing live acknowledgement");
	SplitEcho song;
	int16_t music[] = { 12, -12 }, silence[] = { 0, 0 };
	song.WatchSong();
	require(song.CheckSong(music, 2, silence, 2, 4), "short delay");
	require(song.CheckSong(silence, 2, silence, 2, 4), "legitimate silence");
	require(song.CheckSong(music, 2, silence, 2, 4), "delay after silence");
	require(!song.CheckSong(music, 2, silence, 2, 4), "missing song restart");
	song.WatchSong();
	require(song.CheckSong(music, 2, music, 2, 4), "song restart");

	SplitEcho stalled;
	stalled.Playing = true;
	s.NewCpuRegs[1] = 0;
	stalled.Write({s, 1, 7, 2, false});
	require(!stalled.Advance(s, 300, 100, [&](uint64_t at) { s.Cycle = at; }), "missing player reply");
}

int main()
{
	detect();
	playback();
	recovery();
	std::printf("PASS %zu SNES protocols, malformed transfers, retries and recovery limit\n", std::size(Drivers));
}
