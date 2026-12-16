// Shin Momotarou Densetsu (Japan, Rev 1). Supply a local ROM and an empty output path.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Left = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
static constexpr unsigned Right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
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

	// Skip the logos, then leave the cursor on the first menu item.
	start(rom, root, "200");
	for(int i = 0; i < 570; ++i) {
		int k = (i - 90) % 60;
		step(i < 90 || i >= 303 ? 0 : k < 3 ? Start : k >= 30 && k < 33 ? A : 0);
	}
	auto menu = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "A9E0B5E6B0479871792F8B44F032B71FDB8F12B4.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing analysis profile");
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
			std::printf("Shin Momotarou %u%% music similarity %.5f\n", speed, score);
			if(score < 0.98) throw std::runtime_error("Unexpected music timing");
			if(speed == 200) {
				if(save() != atDouble) throw std::runtime_error("Game-side state changed");
				idle = pcm;
			}
		}
		retro_unload_game();
	}

	// Moving twice sends the same effect ID with opposite phase bits.
	// Each press must yield one short sound and then return to the music.
	fromMenu("200");
	for(int i = 0; i < 180; ++i) {
		step(i < 3 ? Toggle : i >= 60 && i < 63 ? Right : i >= 130 && i < 133 ? Left : 0);
	}
	checkPlayback();
	for(unsigned t : {60, 130}) {
		auto ratio = [&](unsigned a, unsigned b) {
			return level(pcm, a, b) / std::max(1.0, level(idle, a, b));
		};
		if(std::abs(ratio(t-8, t) - 1) > 0.1 || ratio(t, t+6) < 1.5 || std::abs(ratio(t+8, t+12) - 1) > 0.1)
			throw std::runtime_error("Missing or repeated cursor sound");
	}
	retro_unload_game();

	// Confirm, change instruments, play text ticks and start the palace BGM.
	fromMenu("400");
	for(int i = 0; i < 850; ++i) step(i < 3 ? Toggle : i >= 60 && i < 63 ? A : 0);
	checkPlayback();
	if(level(pcm, 120, 240) > 5 || level(pcm, 300, 368) < 50 || level(pcm, 500, 800) < 100)
		throw std::runtime_error("Unexpected opening sequence audio");
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS Shin Momotarou profile reuse, clocks, state, repeated effects and uploads");
}
