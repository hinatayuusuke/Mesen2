// Kyuuyaku Megami Tensei (Japan, Rev 1). Supply a local ROM and an empty output path.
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

	// Skip the publisher logo and the prologue, then wait at I / II.
	start(rom, root, "200");
	for(int i = 0; i < 1050; ++i) {
		int k = (i - 105) % 69;
		step(i >= 930 && i < 933 ? Start : i < 105 || i >= 315 ? 0 :
			k < 3 ? Start : k >= 31 && k < 34 ? A : 0);
	}
	auto menu = save();
	retro_unload_game();
	auto zip = root / "TurboAudio" / "B1D350FDE1AD200D7C331906C3A6FEF7D97A7A97.zip";
	if(!fs::is_regular_file(zip)) throw std::runtime_error("Missing KMT analysis profile");
	const auto modified = fs::last_write_time(zip);

	analyze = false;
	auto load = [&](const char* rate, const std::vector<uint8_t>& state) {
		start(rom, root, rate);
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	};
	auto compare = [&](const char* scene, const std::vector<uint8_t>& state) {
		std::vector<int16_t> reference;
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
				std::printf("KMT %s %u%% music similarity %.5f\n", scene, speed, score);
				if(score < 0.98) throw std::runtime_error("Unexpected music timing");
				if(speed == 200 && save() != atDouble) throw std::runtime_error("Game-side state changed");
			}
			retro_unload_game();
		}
	};
	// Both games use the same driver. I loads a new song directly,
	// while II stops the old song and has a silent interval first.
	for(bool second : {false, true}) {
		load("100", menu);
		for(int i = 0; i < 960; ++i)
			step(second && i >= 65 && i < 68 ? Right :
				(i >= 155 && i < 158) || (second && i >= 400 && i < 403) ? Start : 0);
		auto scene = save();
		retro_unload_game();
		compare(second ? "II" : "I", scene);
	}

	// Repeating the cursor sound alternates 1C and 44 on port 1.
	// Compare high-frequency energy to the same passage with no input.
	auto cursor = [&](bool move) {
		load("400", menu);
		capture = true;
		for(int i = 0; i < 228; ++i) {
			unsigned buttons = i >= 5 && i < 8 ? Toggle : 0;
			if(move && i >= 40 && (i - 40) % 46 < 3 && i < 181)
				buttons |= ((i - 40) / 46) % 2 ? Left : Right;
			step(buttons);
		}
		checkPlayback();
		retro_unload_game();
		return pcm;
	};
	auto idle = cursor(false);
	auto effects = cursor(true);
	auto energy = [](const std::vector<int16_t>& audio, unsigned frame) {
		constexpr unsigned stride = 734 * 2;
		double sum = 0;
		if(audio.size() < (frame + 10) * stride) throw std::runtime_error("Short recording");
		for(unsigned i = frame * stride + 4; i < (frame + 10) * stride; ++i) {
			double d = audio[i] - 2 * audio[i-2] + audio[i-4];
			sum += d * d;
		}
		return sum;
	};
	for(unsigned t : {40, 86, 132, 178}) {
		double ratio = energy(effects, t) / std::max(1.0, energy(idle, t));
		std::printf("KMT cursor at %u, energy ratio %.2f\n", t, ratio);
		if(ratio < 2) throw std::runtime_error("Missing cursor sound");
	}

	for(bool second : {false, true}) {
		load("400", menu);
		capture = true;
		for(int i = 0; i < 450; ++i)
			step(i >= 5 && i < 8 ? Toggle : second && i >= 70 && i < 73 ? Right :
				(i >= 135 && i < 138) || (second && i >= 196 && i < 199) ? Start : 0);
		checkPlayback();
		if(level(pcm, 30, 65) < 100 || level(pcm, 310, 420) < 100 ||
			(second ? level(pcm, 165, 215) > 10 : level(pcm, 165, 215) < 100))
			throw std::runtime_error("Unexpected sound across song transfer");
		retro_unload_game();
	}
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS KMT I/II profile reuse, clocks, state, cursor effects and song transfers");
}
