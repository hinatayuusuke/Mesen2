// Usage: pce_cd_audio game.cue syscard3.pce fresh-directory [start-frame] [voice|short|intro-voice|name|town|loop|mixed|field|hero|hero-cd|xanadu|oedo|cosmic|cosmic2|linda|stream]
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

static bool cachedPlayback(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto variable = static_cast<retro_variable*>(data);
		if(!std::strcmp(variable->key, "mesen2_turbo_auto_analysis")) {
			variable->value = "disabled";
			return true;
		}
	}
	return environment(cmd, data);
}

int main(int argc, char** argv)
{
	if(argc < 4 || argc > 6) return 2;
	std::string mode = argc == 6 ? argv[5] : "";
	bool introVoice = mode == "intro-voice";
	bool stream = mode == "stream";
	bool voice = stream || mode == "voice" || mode == "short" || introVoice || mode == "loop";
	bool town = mode == "town";
	bool name = mode == "name";
	bool oedo = mode == "oedo";
	bool cosmic = mode == "cosmic";
	bool cosmic2 = mode == "cosmic2";
	bool cached = mode == "xanadu" || oedo || cosmic || cosmic2 || mode == "linda";
	bool field = mode == "field" || name || cached;
	bool mixed = mode == "mixed";
	bool hero = mode == "hero" || mode == "hero-cd";
	if(!mode.empty() && !voice && !town && !field && !mixed && !hero) return 2;
	unsigned confirmUntil = 0;
	if(cosmic) confirmUntil = 4200;
	if(oedo) confirmUntil = 2900;
	if(cosmic2) confirmUntil = 2300;
	if(mode == "linda") confirmUntil = 1724;
	auto root = fs::absolute(argv[3]);
	auto rom = fs::absolute(argv[1]).string();
	initHost(root);
	fs::copy_file(argv[2], root / "syscard3.pce");
	start(rom, root, town ? "400" : "100");
	unsigned frame = argc >= 5 ? std::stoul(argv[4]) : 600;
	for(unsigned i = 0; i < frame; ++i) {
		unsigned buttons = i >= 100 && i < 106 ? Run : 0;
		if((field || hero || introVoice) && i >= 650 && i < 1700 && (i - 650) % 120 < 4) buttons = Run;
		if(hero && i >= 1720 && i < 7400 && (i - 1720) % 42 < 4) buttons = 1u << RETRO_DEVICE_ID_JOYPAD_B;
		if(name && i >= 1720 && i < 2370 && (i - 1720) % 105 < 4) buttons = 1u << RETRO_DEVICE_ID_JOYPAD_A;
		if(i >= 1720 && i < confirmUntil && (i - 1720) % 65 < 4) buttons = 1u << RETRO_DEVICE_ID_JOYPAD_A;
		if(town) {
			if(i == 125) buttons |= Toggle;
			if(i > 980 && i % 90 < 4)
				buttons |= Run | (1u << RETRO_DEVICE_ID_JOYPAD_A) | (1u << RETRO_DEVICE_ID_JOYPAD_B);
		}
		step(buttons);
	}
	if(hero) {
		// Other -> System -> BGM. Start in the same room in both modes.
		for(unsigned i = 0; i < 880; ++i) {
			unsigned b = 0;
			auto press = [&](unsigned at, unsigned id, unsigned n = 5) {
				if(i >= at && i < at + n) b |= 1u << id;
			};
			press(50, RETRO_DEVICE_ID_JOYPAD_B, 8);
			for(unsigned j = 0; j < 5; ++j) press(125 + j * 35, RETRO_DEVICE_ID_JOYPAD_DOWN);
			press(330, RETRO_DEVICE_ID_JOYPAD_A, 6);
			press(485, RETRO_DEVICE_ID_JOYPAD_DOWN);
			press(520, RETRO_DEVICE_ID_JOYPAD_DOWN);
			press(561, RETRO_DEVICE_ID_JOYPAD_A, 6);
			for(unsigned j = 0; j < 3; ++j) press(655 + j * 35, RETRO_DEVICE_ID_JOYPAD_DOWN);
			if(mode == "hero-cd") press(773, RETRO_DEVICE_ID_JOYPAD_RIGHT, 6);
			step(b);
		}
	}
	auto state = save();
	if(town) {
		retro_unload_game();
		start(rom, root, "100");
	}
	auto restore = [&]() {
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
		if(hero) {
			for(unsigned i = 0; i < 360; ++i) step(i >= 50 && i < 210 && i % 50 < 5 ? 1u << RETRO_DEVICE_ID_JOYPAD_B : 0);
		} else {
			for(int i = 0; i < (town || field ? 100 : 20); ++i) step();
		}
	};
	restore();
	// End the mixed comparison before the next scripted line even at 4x.
	// Exercise multiple ADPCM DMA refills before the scene changes at 4x.
	const unsigned duration = stream ? 600 : mode == "short" ? 32 : (mode == "voice" || introVoice) ? 90 : mixed ? 150 : 300;
	const unsigned windows = mixed ? 35 : 60;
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

	// A moving score pointer must not create a new profile per note.
	// Run all accelerated comparisons with discovery disabled.
	fs::path archive;
	fs::file_time_type modified{};
	if(cached) {
		for(auto& entry : fs::directory_iterator(root / "TurboAudio")) {
			if(entry.path().extension() != ".zip") continue;
			if(!archive.empty()) throw std::runtime_error("Multiple disc archives");
			archive = entry.path();
		}
		if(archive.empty()) throw std::runtime_error("Missing driver profile");
		modified = fs::last_write_time(archive);
		retro_set_environment(cachedPlayback);
	}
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
		double left = voice ? voiceMatch(normal, pcm, 0) : similarity(normal, pcm, false, windows);
		double right = voice ? voiceMatch(normal, pcm, 1) : similarity(normal, pcm, true, windows);
		// Mixed tracks include independent oscillator phase and sample onsets.
		double threshold = voice ? 0.999 : (mixed || hero || field) ? 0.95 : 0.98;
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
	if(cached && fs::last_write_time(archive) != modified) throw std::runtime_error("Read-only archive changed");
	return passed ? 0 : 1;
}
