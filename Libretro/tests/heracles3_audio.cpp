// Heracles no Eikou III (Japan). Supply a local ROM and an empty output path.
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
	if(argc != 3) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);

	// Start a new game and wait for the first room's music to settle.
	start(rom, root, "200");
	for(int i = 0; i < 2000; ++i) {
		int k = (i - 85) % 55;
		step(i < 85 || i >= 1928 ? 0 : k < 3 ? Start : k >= 25 && k < 28 ? A : 0);
	}
	auto room = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "9A664C160CC97CF9A95AF0A5780B42A2812BAD76.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing Heracles III analysis profile");
	const auto modified = fs::last_write_time(zip);

	analyze = false;
	auto load = [&](const char* rate, const std::vector<uint8_t>& state) {
		start(rom, root, rate);
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	};
	std::vector<int16_t> reference, idle;
	std::vector<uint8_t> atDouble;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		load(rate, room);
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
			std::printf("Heracles III %u%% music similarity %.5f\n", speed, score);
			if(score < 0.98) throw std::runtime_error("Unexpected music timing");
			if(speed == 200) {
				if(save() != atDouble) throw std::runtime_error("Game-side state changed");
				idle = pcm;
			}
		}
		retro_unload_game();
	}

	// Four identical sounds alternate ports 0, 1, 0, 1. The latter two
	// have the same ID as the reply still latched from the first pair.
	load("200", room);
	for(int i = 0; i < 30; ++i) step();
	capture = true;
	for(int i = 0; i < 320; ++i) {
		step(i < 3 ? Toggle : i >= 40 && i < 43 ? X :
			(i >= 105 && i < 108) || (i >= 235 && i < 238) ? Down :
			(i >= 170 && i < 173) || (i >= 300 && i < 303) ? Up : 0);
	}
	checkPlayback();
	if(std::abs(level(pcm, 70, 95) / level(idle, 70, 95) - 1) > 0.05)
		throw std::runtime_error("Unexpected audio before cursor input");
	for(unsigned t : {105, 170, 235, 300}) {
		double ratio = cursorEnergy(pcm, t) / std::max(1.0, cursorEnergy(idle, t));
		std::printf("Heracles III cursor at %u, energy ratio %.2f\n", t, ratio);
		if(ratio < 2) throw std::runtime_error("Missing cursor effect");
	}
	retro_unload_game();

	// Replay from power-on through the title fade, map upload and room.
	start(rom, root, "400");
	capture = true;
	for(int i = 0; i < 900; ++i)
		step(i >= 4 && i < 7 ? Toggle : i >= 220 && i < 223 ? Start :
			(i >= 365 && i < 368) || (i >= 500 && i < 503) || (i >= 555 && i < 558) ? A : 0);
	checkPlayback();
	if(level(pcm, 140, 200) < 50 || level(pcm, 650, 840) < 100)
		throw std::runtime_error("Silent title or room music");
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS Heracles III profile reuse, clocks, game state, dual-port effects and transfers");
}
