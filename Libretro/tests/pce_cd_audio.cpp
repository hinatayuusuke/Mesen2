// Usage: pce_cd_audio game.cue syscard3.pce fresh-directory [start-frame] [voice|town]
#include "audio_test_host.h"
#include "audio_similarity.h"
#include <array>

static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static constexpr unsigned Run = 1u << RETRO_DEVICE_ID_JOYPAD_START;

static void step(unsigned buttons = 0)
{
	pad = buttons;
	retro_run();
}

static std::vector<uint8_t> save()
{
	std::vector<uint8_t> state(retro_serialize_size());
	if(!retro_serialize(state.data(), state.size())) throw std::runtime_error("Save failed");
	return state;
}

// libretro rounds the frame budget to whole samples. For a short ADPCM
// utterance compare PCM directly, allowing one sample of timing jitter.
static double voiceMatch(const std::vector<int16_t>& normal, const std::vector<int16_t>& fast, unsigned channel)
{
	size_t frames = std::min(normal.size(), fast.size()) / 2;
	size_t identical = 0, audible = 0;
	for(size_t i = 1; i + 1 < frames; ++i) {
		size_t j = i * 2 + channel;
		int16_t x = fast[j];
		if(std::abs(int(x)) > 128) audible++;
		if(x == normal[j] || x == normal[j-2] || x == normal[j+2]) identical++;
	}
	if(audible < 1000) throw std::runtime_error("Missing voice");
	return double(identical) / (frames - 2);
}

int main(int argc, char** argv)
{
	if(argc < 4 || argc > 6) return 2;
	bool voice = argc == 6 && std::string(argv[5]) == "voice";
	bool town = argc == 6 && std::string(argv[5]) == "town";
	if(argc == 6 && !voice && !town) return 2;
	auto root = fs::absolute(argv[3]);
	auto rom = fs::absolute(argv[1]).string();
	initHost(root);
	fs::copy_file(argv[2], root / "syscard3.pce");
	start(rom, root, town ? "400" : "100");
	unsigned frame = argc >= 5 ? std::stoul(argv[4]) : 600;
	for(unsigned i = 0; i < frame; ++i) {
		unsigned buttons = i >= 100 && i < 106 ? Run : 0;
		if(town) {
			if(i == 125) buttons |= Toggle;
			if(i > 980 && i % 90 < 4)
				buttons |= Run | (1u << RETRO_DEVICE_ID_JOYPAD_A) | (1u << RETRO_DEVICE_ID_JOYPAD_B);
		}
		step(buttons);
	}
	auto state = save();
	if(town) {
		retro_unload_game();
		start(rom, root, "100");
	}
	auto restore = [&]() {
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
		for(int i = 0; i < (town ? 100 : 20); ++i) step();
	};
	restore();
	const unsigned duration = voice ? 90 : 300;
	const std::array<unsigned,5> rates = {150,200,250,300,400};
	std::array<std::vector<uint8_t>, rates.size()> expected;
	capture = true;
	for(unsigned i = 0; i < duration; ++i) step();
	auto normal = pcm;
	capture = false;
	unsigned elapsed = duration;
	for(unsigned i = 0; i < rates.size(); ++i) {
		while(elapsed < duration * rates[i] / 100) { step(); ++elapsed; }
		expected[i] = save();
	}
	retro_unload_game();

	bool passed = true;
	std::puts(voice ? "speed_percent,sample_frames,left_pcm_match,right_pcm_match,state_equal,active" :
		"speed_percent,sample_frames,left_similarity,right_similarity,state_equal,active");
	for(unsigned i = 0; i < rates.size(); ++i) {
		auto rate = std::to_string(rates[i]);
		start(rom, root, rate.c_str());
		restore();
		retro_system_av_info av = {};
		retro_get_system_av_info(&av);
		capture = true;
		for(unsigned j = 0; j < duration; ++j) step(j < 3 ? Toggle : 0);
		bool equal = save() == expected[i];
		double left = voice ? voiceMatch(normal, pcm, 0) : similarity(normal, pcm);
		double right = voice ? voiceMatch(normal, pcm, 1) : similarity(normal, pcm, true);
		double threshold = voice ? 0.999 : 0.98;
		std::printf("%u,%zu,%.6f,%.6f,%d,%d\n", rates[i], pcm.size()/2, left, right, equal, active && !fallback);
		std::fflush(stdout);
		passed &= equal && active && !fallback && pcm.size()/2 == size_t(duration*44100.0/av.timing.fps) &&
			left >= threshold && right >= threshold;
		step(Toggle);
		step();
		step(Toggle);
		restore();
		pcm.clear();
		for(unsigned j = 0; j < 60; ++j) step();
		if(std::none_of(pcm.begin(), pcm.end(), [](int16_t x){ return std::abs(int(x)) > 128; }))
			throw std::runtime_error("No CD output after toggling and loading");
		retro_unload_game();
	}
	retro_deinit();
	return passed ? 0 : 1;
}
