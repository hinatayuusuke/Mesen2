#pragma once
#include "libretro.h"
#include <algorithm>
#include <cstdint>
#include <vector>

// One frontend frame can cover several NES or SNES frames. Keep time in hundredths
// and round cumulative game time up, so the sound driver can finish its tick.
class NesTurbo
{
	bool _pressed = false;
	bool _active = false;
	unsigned _lead = 0;
	unsigned _speed = 100;
	unsigned _rate = 0;
	double _samplesDue = 0;
	std::vector<int16_t> _pcm;
	unsigned _weight = 0;
	int _left = 0, _right = 0;

public:
	bool Enabled = true;
	bool NormalSpeedAudio = true;
	bool Exclusive = false;
	unsigned Multiplier = 200;
	unsigned Button = RETRO_DEVICE_ID_JOYPAD_R3;
	unsigned Speed() const { return _speed; }

	void ClearAudio()
	{
		_samplesDue = 0;
		_pcm.clear();
		_weight = 0;
		_left = _right = 0;
	}

	void Reset()
	{
		_pressed = _active = false;
		_lead = 0;
		_speed = 100;
		ClearAudio();
	}

	unsigned Advance(bool down, unsigned rate)
	{
		if(!Enabled) {
			_active = false;
		} else if(down && !_pressed) {
			_active = !_active;
		}
		_pressed = down;
		unsigned speed = _active ? Multiplier : 100;
		if(speed != _speed || rate != _rate) {
			_lead = 0;
			_speed = speed;
			_rate = rate;
			ClearAudio();
		}
		unsigned frames = (_speed - _lead + 99) / 100;
		_lead += frames * 100 - _speed;
		return frames;
	}

	void Append(const int16_t* samples, size_t frames, bool compensated)
	{
		if(compensated) {
			// The isolated APU or SPC already produced real-time stereo PCM.
			_pcm.insert(_pcm.end(), samples, samples + frames * 2);
			_weight = 0;
			_left = _right = 0;
			return;
		}
		// Unrecognized driver or temporary DMC fallback. Box-filter the
		// native stream at the game speed, carrying fractions across calls.
		for(size_t i = 0; i < frames; i++) {
			unsigned remaining = 100;
			while(remaining) {
				unsigned n = std::min(remaining, _speed - _weight);
				_left += int(n) * int(samples[i * 2]);
				_right += int(n) * int(samples[i * 2 + 1]);
				remaining -= n;
				_weight += n;
				if(_weight == _speed) {
					_pcm.push_back(int16_t(_left / int(_weight)));
					_pcm.push_back(int16_t(_right / int(_weight)));
					_weight = 0;
					_left = _right = 0;
				}
			}
		}
	}

	void Flush(retro_audio_sample_batch_t send, double fps)
	{
		_samplesDue += _rate / fps;
		size_t frames = size_t(_samplesDue);
		_samplesDue -= frames;
		// Bound latency after repeated transitions or frontend backpressure.
		if(_pcm.size() > 6 * frames) {
			_pcm.erase(_pcm.begin(), _pcm.end() - 4 * frames);
		}
		if(_pcm.size() < frames * 2) {
			_pcm.resize(frames * 2, 0);
		}
		size_t sent = send ? std::min(frames, send(_pcm.data(), frames)) : frames;
		_pcm.erase(_pcm.begin(), _pcm.begin() + sent * 2);
	}
};
