// Dark Half (Japan). Supply a local ROM and an empty output path.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Up = 1u << RETRO_DEVICE_ID_JOYPAD_UP;
static constexpr unsigned Down = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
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
	if(argc != 3) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);

	// Skip the logos, save in the silent menu, then wait at the first dialogue.
	start(rom, root, "200");
	for(int i = 0; i < 440; ++i)
		step((i >= 175 && i < 178) || (i >= 298 && i < 301) ? Start : 0);
	auto menu = save();
	for(int i = 440; i < 1400; ++i)
		step((i >= 465 && i < 468) || (i >= 610 && i < 613) ? A : 0);
	auto forest = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "70F4E9C39EEEFC00DFB35E77C604372B305AAE03.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing Dark Half analysis profile");
	const auto modified = fs::last_write_time(zip);

	analyze = false;
	auto load = [&](const char* rate, const std::vector<uint8_t>& state) {
		start(rom, root, rate);
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	};
	std::vector<int16_t> reference;
	std::vector<uint8_t> atDouble;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		load(rate, forest);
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
			std::printf("Dark Half %u%% music similarity %.5f\n", speed, score);
			if(score < 0.98) throw std::runtime_error("Unexpected music timing");
			if(speed == 200 && save() != atDouble) throw std::runtime_error("Game-side state changed");
		}
		retro_unload_game();
	}

	// Port 1 acknowledges 80, 00, 80, 00. All four edges must sound
	// once, including both zero commands. Check the silence between them.
	load("200", menu);
	capture = true;
	for(int i = 0; i < 400; ++i) {
		step(i >= 30 && i < 33 ? Toggle :
			(i >= 85 && i < 88) || (i >= 245 && i < 248) ? Down :
			(i >= 165 && i < 168) || (i >= 325 && i < 328) ? Up : 0);
	}
	checkPlayback();
	for(unsigned t : {85, 165, 245, 325}) {
		double effect = level(pcm, t, t + 15);
		std::printf("Dark Half cursor at %u, level %.2f\n", t, effect);
		if(effect < 100 || level(pcm, t + 25, t + 65) > 5)
			throw std::runtime_error("Missing or repeated cursor effect");
	}
	retro_unload_game();

	// Start at 4x with a cached profile. The menu and forest loads use
	// both phases of the transfer request, including a very short block.
	start(rom, root, "400");
	capture = true;
	for(int i = 0; i < 550; ++i)
		step(i >= 4 && i < 7 ? Toggle : (i >= 48 && i < 50) || (i >= 82 && i < 84) ? Start :
			(i >= 135 && i < 137) || (i >= 185 && i < 187) ? A : 0);
	checkPlayback();
	if(level(pcm, 65, 95) < 100 || level(pcm, 110, 130) > 5 ||
		level(pcm, 135, 155) < 100 || level(pcm, 230, 520) < 100)
		throw std::runtime_error("Unexpected title, menu or forest audio");
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS Dark Half profile reuse, clocks, game state, zero-valued effects and transfers");
}
