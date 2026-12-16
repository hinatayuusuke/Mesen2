// Dragon Quest VI (Japan). Supply a local ROM and an empty output path.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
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

// The short confirmation sound has much more high-frequency energy than the
// accompaniment. Compare second differences within each stereo channel.
static double effectEnergy(const std::vector<int16_t>& audio, unsigned frame)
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
	if(argc != 3 && (argc != 4 || std::strcmp(argv[3], "--opening"))) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);

	// Skip the opening logos, create an adventure log and enter a letter.
	start(rom, root, "200");
	for(int i = 0; i < 570; ++i) {
		int k = (i - 85) % 55;
		step(i < 85 || i >= 388 ? 0 : k < 3 ? Start : k >= 25 && k < 28 ? A : 0);
	}
	for(int i = 0; i < 450; ++i)
		step((i >= 40 && i < 43) || (i >= 345 && i < 348) ? A :
			i >= 160 && i < 163 ? Right : i >= 255 && i < 258 ? Left : 0);
	auto menu = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "3E699DC7E064D6AC84B1981AA150FDF1672B5456.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing DQ6 analysis profile");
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
			std::printf("DQ6 %u%% music similarity %.5f\n", speed, score);
			if(score < 0.98) throw std::runtime_error("Unexpected music timing");
			if(speed == 200) {
				if(save() != atDouble) throw std::runtime_error("Game-side state changed");
				idle = pcm;
			}
		}
		retro_unload_game();
	}

	// A name-entry sound uploads its own sequence. Check both the
	// transient and the continued position of the underlying music.
	load("200", menu);
	for(int i = 0; i < 30; ++i) step();
	capture = true;
	for(int i = 0; i < 320; ++i)
		step(i < 3 ? Toggle : i >= 40 && i < 43 ? Right : i >= 110 && i < 113 ? Left :
			i >= 195 && i < 198 ? A : 0);
	checkPlayback();
	double ratio = effectEnergy(pcm, 195) / std::max(1.0, effectEnergy(idle, 195));
	double continuity = similarity(idle, pcm);
	std::printf("DQ6 confirmation energy ratio %.2f, music similarity %.5f\n", ratio, continuity);
	if(ratio < 2 || std::abs(level(pcm, 170, 190) / level(idle, 170, 190) - 1) > 0.05 ||
		continuity < 0.97) throw std::runtime_error("Missing effect or interrupted music");
	retro_unload_game();

	if(argc == 4) {
		// Reuse the profile from power-on. Switch before the opening
		// transfers, then advance through name entry and campfire dialogue.
		start(rom, root, "400");
		capture = true;
		for(int i = 0; i < 1500; ++i) {
			int k = (i - 85) % 55;
			step(i < 85 ? 0 : i < 170 ? (k < 3 ? Start : k >= 25 && k < 28 ? A : 0) :
				i >= 180 && i < 183 ? Toggle : i >= 195 && (i - 195) % 10 < 3 ? A : 0);
		}
		checkPlayback();
		for(unsigned t : {210, 500, 770, 1150}) {
			if(level(pcm, t, t + 80) < 50) throw std::runtime_error("Silent opening or dialogue");
		}
		retro_unload_game();
		std::puts("PASS DQ6 cold start, uploads and campfire dialogue");
	}
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS DQ6 profile reuse, clocks, game state and effect");
}
