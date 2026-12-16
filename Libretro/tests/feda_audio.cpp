// FEDA (Japan). Supply a local ROM and an empty output path.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Left = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static bool analyze = true;

static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto* var = static_cast<retro_variable*>(data);
		// With automatic frame skipping, cached PPU tile rows depend on host
		// render time. Render every frame for the byte-for-byte state check.
		if(!std::strcmp(var->key, "mesen_snes_disable_frame_skipping")) {
			var->value = "enabled";
			return true;
		}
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

static double level(const std::vector<int16_t>& audio, unsigned from, unsigned to)
{
	// 44.1 kHz stereo, about 60.1 frames per second.
	constexpr unsigned stride = 734 * 2;
	if(audio.size() < to * stride) throw std::runtime_error("Short recording");
	double sum = 0;
	for(unsigned i = from * stride; i < to * stride; ++i) sum += std::abs(int(audio[i]));
	return sum / (stride * (to - from));
}

static void checkPlayback()
{
	if(!active || fallback) throw std::runtime_error("Missing or interrupted normal-speed playback");
}

int main(int argc, char** argv)
{
	bool map = argc == 4 && !std::strcmp(argv[3], "--map");
	if(argc != 3 && !map) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);

	// Leave the first song running. The game sends new notes every frame.
	start(rom, root, "200");
	for(int i = 0; i < 610; ++i) step();
	auto opening = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "33ABD6C2EB5DBC55028A3C830CB51C5D4B1B9918.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing FEDA analysis profile");
	const auto modified = fs::last_write_time(zip);

	analyze = false;
	auto load = [&](const char* rate, const std::vector<uint8_t>& state) {
		start(rom, root, rate);
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	};
	auto compare = [&](const char* scene, const std::vector<uint8_t>& state) {
		std::vector<int16_t> reference, idle;
		std::vector<uint8_t> atDouble;
		for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
			load(rate, state);
			for(int i = 0; i < 30; ++i) step();
			capture = true;
			unsigned speed = std::stoul(rate);
			for(int i = 0; i < 320; ++i) step(i < 3 && speed > 100 ? Toggle : 0);
			if(speed == 100) {
				reference = pcm;
				for(int i = 0; i < 320; ++i) step();
				atDouble = save();
			} else {
				checkPlayback();
				double score = similarity(reference, pcm);
				std::printf("FEDA %s %u%% music similarity %.5f\n", scene, speed, score);
				if(score < 0.98) throw std::runtime_error("Unexpected music timing");
				if(speed == 200 && save() != atDouble) throw std::runtime_error("Game-side state changed");
				if(speed == 400) idle = pcm;
			}
			retro_unload_game();
		}
		return idle;
	};
	compare("opening", opening);

	// Trigger the title, Start sound and opening cutscene while at 4x.
	load("400", opening);
	capture = true;
	for(int i = 0; i < (map ? 5010 : 540); ++i) {
		unsigned buttons = i < 3 ? Toggle : 0;
		if(i >= 30 && i <= 311 && (i - 30) % 14 < 2) buttons |= Start;
		if(i >= 125 && i <= 4661 && (i - 125) % 12 < 2) buttons |= A;
		step(buttons);
	}
	checkPlayback();
	if(level(pcm, 50, 95) < 100 || level(pcm, 200, 300) < 100)
		throw std::runtime_error("Missing title or cutscene music");
	if(map) {
		// After the scripted battle and the first chapter, enter a map
		// location. Compare against playback without the confirmation sound.
		auto world = save();
		retro_unload_game();
		auto idle = compare("map", world);
		load("400", world);
		for(int i = 0; i < 30; ++i) step();
		capture = true;
		for(int i = 0; i < 320; ++i) step(i < 3 ? Toggle : i >= 70 && i < 73 ? Left : 0);
		checkPlayback();
		// The resampler's fractional phase can differ after unloading a
		// game. Compare the stereo amplitude envelope in 1 ms windows.
		auto envelopeDifference = [&](unsigned from, unsigned to) {
			constexpr unsigned block = 44 * 2;
			constexpr unsigned stride = 734 * 2;
			if(std::min(pcm.size(), idle.size()) < to * stride) throw std::runtime_error("Short map recording");
			double sum = 0;
			for(unsigned i = from * stride; i + block <= to * stride; i += block) {
				int difference = 0;
				for(unsigned j = i; j < i + block; ++j)
					difference += std::abs(int(pcm[j])) - std::abs(int(idle[j]));
				sum += std::abs(difference);
			}
			return sum / (stride * (to - from));
		};
		double before = envelopeDifference(10, 65);
		double effect = envelopeDifference(72, 95);
		std::printf("FEDA map envelope difference before %.2f, during %.2f\n", before, effect);
		if(before > 15 || effect < 40 || effect < 5 * before)
			throw std::runtime_error("Missing or mistimed map effect");
		std::puts("PASS FEDA battle, map and effect");
	}
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS FEDA profile reuse, clocks, game state, and transitions");
}
