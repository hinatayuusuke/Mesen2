// Romancing Sa-Ga 2 (Japan). Supply a local ROM and an empty output path.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
static constexpr unsigned Left = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
static constexpr unsigned B = 1u << RETRO_DEVICE_ID_JOYPAD_B;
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

	// Skip the logo, start a new game and wait at character selection.
	start(rom, root, "200");
	for(int i = 0; i < 410; ++i)
		step((i >= 100 && i < 103) || (i >= 220 && i < 223) ? Start : 0);
	auto menu = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "0D3423A9D7E315A15FF8A3BE588C65BD110E3D65.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing RS2 analysis profile");
	const auto modified = fs::last_write_time(zip);

	analyze = false;
	auto load = [&](const char* rate, const std::vector<uint8_t>& state) {
		start(rom, root, rate);
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	};
	std::vector<int16_t> reference, idle;
	std::vector<uint8_t> atDouble;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		load(rate, menu);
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
			std::printf("RS2 %u%% music similarity %.5f\n", speed, score);
			if(score < 0.98) throw std::runtime_error("Unexpected music timing");
			if(speed == 200) {
				if(save() != atDouble) throw std::runtime_error("Game-side state changed");
				idle = pcm;
			}
		}
		retro_unload_game();
	}

	// All four inputs send the same port-0-only command. A failed
	// handshake used to cause a one-frame fallback for each event.
	load("200", menu);
	for(int i = 0; i < 30; ++i) step();
	capture = true;
	for(int i = 0; i < 320; ++i) {
		step(i < 3 ? Toggle : i >= 80 && i < 83 ? Right : i >= 160 && i < 163 ? Left :
			i >= 230 && i < 233 ? A : i >= 300 && i < 303 ? B : 0);
	}
	checkPlayback();
	if(std::abs(level(pcm, 60, 77) / level(idle, 60, 77) - 1) > 0.05)
		throw std::runtime_error("Music changed before input");
	for(unsigned t : {80, 160, 230, 300}) {
		double ratio = cursorEnergy(pcm, t) / std::max(1.0, cursorEnergy(idle, t));
		std::printf("RS2 effect at %u, high-frequency energy ratio %.2f\n", t, ratio);
		if(ratio < 2) throw std::runtime_error("Missing menu effect");
	}
	retro_unload_game();

	if(argc == 4) {
		// Create the character, advance the minstrel's story and enter
		// the first cave battle. Keep the same profile through song changes.
		start(rom, root, "400");
		for(int i = 0; i < 2200; ++i) {
			int k = (i - 100) % 60;
			step(i < 100 || i >= 2173 ? 0 : k < 3 ? Start : k >= 30 && k < 33 ? A : 0);
		}
		capture = true;
		for(int i = 0; i < 2000; ++i)
			step(i < 3 ? Toggle : i >= 16 && (i - 16) % 13 < 3 ? A : 0);
		checkPlayback();
		for(unsigned t : {100, 1000, 1240, 1400, 1760}) {
			if(level(pcm, t, t + 80) < 50) throw std::runtime_error("Silent story or battle");
		}
		retro_unload_game();
		std::puts("PASS RS2 story, battle and return to the cave");
	}
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS RS2 profile reuse, clocks, game state and standalone menu commands");
}
