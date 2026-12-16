// Japanese Dragon Quest V. Supply a local ROM and an empty output path.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static bool analyze = true;

static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto* var = static_cast<retro_variable*>(data);
		if(!std::strcmp(var->key, "mesen2_turbo_auto_analysis")) {
			var->value = analyze ? "enabled" : "disabled";
			return true;
		}
	}
	return environment(cmd, data);
}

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

static void checkPlayback()
{
	if(!active || fallback || std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; })) {
		throw std::runtime_error("Missing or interrupted DQ5 playback");
	}
}

int main(int argc, char** argv)
{
	if(argc != 3) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);

	// Skip the credits, create a file and wait on the name entry screen.
	start(rom, root, "200");
	for(int i = 0; i < 730; ++i) {
		int k = (i - 85) % 55;
		step(i < 85 || i >= 415 ? 0 : k < 3 ? Start : k >= 25 && k < 28 ? A : 0);
	}
	auto menu = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "1C47ED62C561D7965FE5DC2A03F4C37FEB4A46B5.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("No DQ5 analysis profile");
	const auto modified = fs::last_write_time(zip);

	analyze = false;
	auto fromMenu = [&](const char* rate) {
		start(rom, root, rate);
		if(!retro_unserialize(menu.data(), menu.size())) throw std::runtime_error("Load failed");
		for(int i = 0; i < 30; ++i) step();
		capture = true;
	};
	std::vector<int16_t> reference, idle;
	std::vector<uint8_t> atDouble;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		fromMenu(rate);
		unsigned speed = std::stoul(rate);
		for(int i = 0; i < 320; ++i) step(i < 3 && speed > 100 ? Toggle : 0);
		if(speed == 100) {
			reference = pcm;
			for(int i = 0; i < 320; ++i) step();
			atDouble = save();
		} else {
			checkPlayback();
			double score = similarity(reference, pcm);
			std::printf("DQ5 %u%% music similarity %.5f\n", speed, score);
			if(score < 0.98) throw std::runtime_error("Unexpected music timing");
			if(speed == 200) {
				if(save() != atDouble) throw std::runtime_error("Game-side state changed");
				idle = pcm;
			}
		}
		retro_unload_game();
	}

	// Confirm one letter. Require the same music before the input and
	// a prompt audio change afterwards, with no intervening native buffer.
	fromMenu("200");
	for(int i = 0; i < 320; ++i) step(i < 3 ? Toggle : i >= 60 && i < 63 ? A : 0);
	checkPlayback();
	// The resampler phase can vary by a few samples between reloads.
	// Compare the amplitude around the input with the no-input recording.
	auto level = [](const std::vector<int16_t>& audio, unsigned from, unsigned to) {
		constexpr unsigned samplesPerFrame = 734 * 2; // 44.1 kHz stereo, ~60.1 fps
		if(audio.size() < to * samplesPerFrame) throw std::runtime_error("Short audio buffer");
		double sum = 0;
		for(unsigned i = from * samplesPerFrame; i < to * samplesPerFrame; ++i) sum += std::abs(int(audio[i]));
		return sum;
	};
	auto ratio = [&](unsigned from, unsigned to) {
		return level(pcm, from, to) / std::max(1.0, level(idle, from, to));
	};
	if(std::abs(ratio(40, 58) - 1) > 0.05 || ratio(60, 68) < 1.5 || std::abs(ratio(100, 120) - 1) > 0.05)
		throw std::runtime_error("Missing or delayed confirmation sound");
	retro_unload_game();

	// Complete the name, enter the castle, then advance into the ship
	// sequence. Dialogue repeatedly polls the SPC while effects play.
	start(rom, root, "400");
	for(int i = 0; i < 2200; ++i) {
		int k = (i - 85) % 55;
		step(i < 85 ? 0 : k < 3 ? Start : k >= 25 && k < 28 ? A : 0);
	}
	capture = true;
	for(int i = 0; i < 2150; ++i) {
		step(i >= 20 && i < 23 ? Toggle : i >= 50 && (i - 50) % 9 < 2 ? A : 0);
		if(i == 1000) {
			checkPlayback();
			pcm.clear();
		}
	}
	checkPlayback();
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS DQ5 profile reuse, clocks, effect, state, polling and transfers");
}
