#pragma once
#include "pch.h"

class Spc;
class Dsp;
class IkumSequencer;
namespace SnesAudio
{
	class Driver;
	class Analysis;
	enum class Protocol;
}

// The console always runs the original SPC. Only the isolated player's
// output is substituted, and only after checking the decoded protocol.
class SnesTurboAudio final
{
public:
	SnesTurboAudio(Spc& live, string hash);
	~SnesTurboAudio();
	void Configure(unsigned speed, bool analyze, bool playback);
	void Write(uint8_t port, uint8_t value);
	Dsp* FinishBuffer();
	bool Active() const { return _active; }

private:
	Spc& _live;
	unique_ptr<Spc> _player;
	unique_ptr<IkumSequencer> _ikum;
	unique_ptr<SnesAudio::Driver> _driver;
	unique_ptr<SnesAudio::Analysis> _analysis;
	string _hash;
	string _generation;
	string _savedProfile;
	bool _verified = false;
	bool _analyze = false;
	bool _active = false;
	unsigned _speed = 100;
	unsigned _matchedSamples = 0;
	uint64_t _liveCycle = 0;
	uint64_t _target = 0;
	unsigned _fraction = 0;

	string Profile(SnesAudio::Protocol protocol) const;
	void RestoreProfile();
	bool DriverReady() const;
	void Snapshot();
	void Stop();
	void Reject();
	void Verify();
	bool Advance(uint64_t target);
};
