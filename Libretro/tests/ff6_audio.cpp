// Final Fantasy VI (Japan). Supply a local ROM and an empty output path.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Up = 1u << RETRO_DEVICE_ID_JOYPAD_UP;
static constexpr unsigned Down = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
static constexpr unsigned X = 1u << RETRO_DEVICE_ID_JOYPAD_X;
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

// The short cursor sound has much more high-frequency energy than the
// accompaniment. Compare second differences within each stereo channel.
static double cursorEnergy(const std::vector<int16_t>& audio, unsigned frame)
{
	constexpr unsigned stride = 734 * 2;
	unsigned end = (frame + 7) * stride;
	if(audio.size() < end) throw std::runtime_error("Short menu recording");
	double energy = 0;
	for(unsigned i = frame * stride + 4; i < end; ++i) {
		double d = audio[i] - 2 * audio[i-2] + audio[i-4];
		energy += d * d;
	}
	return energy;
}

static void checkPlayback()
{
	if(!active || fallback) throw std::runtime_error("Missing or interrupted normal-speed playback");
}

int main(int argc, char** argv)
{
	if(argc != 3 && (argc != 4 || std::strcmp(argv[3], "--battle"))) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);

	// Skip the title and wait for the opening narration.
	start(rom, root, "200");
	for(int i = 0; i < 950; ++i) {
		int k = (i - 100) % 60;
		step(i < 100 || i >= 493 ? 0 : k < 3 ? Start : k >= 30 && k < 33 ? A : 0);
	}
	auto intro = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "1C6A6DD90D3463F4532202199885A2C0E9A485F6.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing FFVI analysis profile");
	const auto modified = fs::last_write_time(zip);

	analyze = false;
	auto load = [&](const char* rate, const std::vector<uint8_t>& state) {
		start(rom, root, rate);
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	};
	std::vector<int16_t> reference;
	std::vector<uint8_t> atDouble;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		load(rate, intro);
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
			std::printf("FFVI %u%% music similarity %.5f\n", speed, score);
			if(score < 0.98) throw std::runtime_error("Unexpected music timing");
			if(speed == 200 && save() != atDouble) throw std::runtime_error("Game-side state changed");
		}
		retro_unload_game();
	}

	if(argc == 4) {
		// March to Narshe. This sequence includes repeated effects with
		// identical IDs and regular F0 commands between song transfers.
		load("400", intro);
		for(int i = 950; i < 3300; ++i) step();
		capture = true;
		for(int i = 0; i < 3400; ++i) step(i < 3 ? Toggle : i >= 10 && (i - 10) % 13 < 3 ? A : 0);
		checkPlayback();
		auto narshe = save();
		retro_unload_game();

		// Compare a cursor move with an idle menu over the same music.
		std::vector<int16_t> idle;
		for(bool move : {false, true}) {
			load("200", narshe);
			capture = true;
			for(int i = 0; i < 190; ++i) {
				step(i >= 30 && i < 33 ? Toggle : i >= 70 && i < 73 ? X :
					move && i >= 160 && i < 163 ? Down : 0);
			}
			checkPlayback();
			if(!move) {
				idle = pcm;
			} else {
				if(cursorEnergy(pcm, 160) < 2 * cursorEnergy(idle, 160) ||
					std::abs(level(pcm, 146, 158) / level(idle, 146, 158) - 1) > 0.1)
					throw std::runtime_error("Menu effect missing or mistimed");
			}
			retro_unload_game();
		}

		// The first battle loads mode 7 data before its sample blocks.
		// Attack, wait for the victory theme and return to town.
		load("400", narshe);
		capture = true;
		for(int i = 0; i < 1600; ++i)
			step(i < 3 ? Toggle : i >= 20 && i < 450 ? Up : i >= 470 && (i - 470) % 13 < 3 ? A : 0);
		checkPlayback();
		for(unsigned t : {300, 580, 840, 1050, 1300}) {
			if(level(pcm, t, t + 80) < 100) throw std::runtime_error("Silent battle transition");
		}
		retro_unload_game();
		std::puts("PASS FFVI march, menu, first battle and return to Narshe");
	}
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS FFVI profile reuse, music clocks and game state");
}
