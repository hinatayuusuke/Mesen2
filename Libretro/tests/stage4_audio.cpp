// Shared Linux frontend for the second set of SNES RPGs.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned B = 1u << RETRO_DEVICE_ID_JOYPAD_B;
static constexpr unsigned Down = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
static constexpr unsigned Up = 1u << RETRO_DEVICE_ID_JOYPAD_UP;
static constexpr unsigned Left = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
static constexpr unsigned Right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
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

static void checkPlayback()
{
	if(!active || fallback) throw std::runtime_error("Missing or interrupted normal-speed playback");
}

int main(int argc, char** argv)
{
	if(argc != 4 && argc != 5) return 2;
	std::string game = argv[1];
	auto rom = fs::absolute(argv[2]).string();
	auto root = fs::absolute(argv[3]);
	initHost(root);
	retro_set_environment(options);

	// Stop at a reproducible scene without further controller input.
	int frames = 380;
	if(game == "ff4") frames = 390;
	if(game == "rs3") frames = 350;
	if(game == "dq12") frames = 370;
	if(game == "smt" || game == "smt2") frames = 1590;
	start(rom, root, "200");
	for(int i = 0; i < frames; ++i) {
		int k = (i - 85) % 55;
		if(game == "dq12") step(i >= 195 && i < 198 ? Start : 0);
		else step(game == "ct" || i < 85 ? 0 : k < 3 ? Start : k >= 25 && k < 28 ? A : 0);
	}
	auto menu = save();
	retro_unload_game();
	fs::path zip;
	for(const auto& file : fs::directory_iterator(root / "TurboAudio")) {
		if(file.path().extension() == ".zip") zip = file.path();
	}
	if(zip.empty()) throw std::runtime_error("Missing analysis profile");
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
				std::printf("%s %u%% music similarity %.5f\n", scene, speed, score);
				if(score < 0.98) throw std::runtime_error("Unexpected music timing");
				if(speed == 200 && save() != atDouble) throw std::runtime_error("Game-side state changed");
			}
			retro_unload_game();
		}
	};

	if(game == "dq12") {
		// Use one cached profile for both adventures. Stop at name entry.
		for(bool second : {false, true}) {
			load("100", menu);
			for(int i = 0; i < 460; ++i) {
				step(second && i >= 5 && i < 8 ? Down : i >= 40 && (i - 40) % 50 < 3 ? A : 0);
			}
			auto scene = save();
			retro_unload_game();
			compare(second ? "DQ II" : "DQ I", scene);
		}
	} else {
		compare(game.c_str(), menu);
	}

	if(game == "smt" || game == "smt2") {
		// A clear between two SPC polls used to swallow the first
		// two button sounds in I and the first in II at 4x.
		std::vector<int16_t> idle;
		for(bool press : {false, true}) {
			load("400", menu);
			capture = true;
			for(int i = 0; i < 195; ++i)
				step(i >= 1 && i < 4 ? Toggle : press && i >= 25 && (i - 25) % 20 < 3 ? A : 0);
			checkPlayback();
			if(!press) idle = pcm;
			else {
				for(unsigned n = 0; n < 3; ++n) {
					unsigned t = game == "smt" ? 25 + 20 * n : 45 + 60 * n;
					double quiet = 0, sound = 0;
					for(unsigned i = 1467 * t; i < 1467 * (t + 8); ++i) {
						quiet += double(idle.at(i)) * idle[i];
						sound += double(pcm.at(i)) * pcm[i];
					}
					if(sound < 1.3 * quiet || !sound) throw std::runtime_error("Missing button sound");
				}
			}
			retro_unload_game();
		}
	}

	if(game == "sd2" && argc == 5 && !std::strcmp(argv[4], "--river")) {
		// Follow the introduction to the first river crossing.
		start(rom, root, "400");
		for(int i = 0; i < 1300; ++i) {
			unsigned button = 0;
			for(int t : {85, 195, 310, 430, 540}) if(i >= t && i < t + 4) button = Start;
			for(int t : {270, 370, 480, 620, 790}) if(i >= t && i < t + 4) button = B;
			step(button);
		}
		for(int i = 0; i < 1970; ++i)
			step(i >= 5 && i < 8 ? Toggle : i >= 22 && (i - 22) % 20 < 3 ? B : 0);
		checkPlayback();
		step(Toggle);
		for(int i = 1; i < 720; ++i)
			step(i < 10 ? 0 : i < 200 ? Down : i < 330 ? Left : i < 438 ? Down :
				i < 450 ? 0 : i < 690 ? Right : 0);
		auto river = save();
		retro_unload_game();
		std::vector<int16_t> idle;
		for(bool walk : {false, true}) {
			load("400", river);
			capture = true;
			for(int i = 0; i < 240; ++i) {
				step(i == 1 ? Toggle : !walk || i < 10 || i >= 220 ? 0 :
					(i - 10) % 30 < 15 ? Down | Left : Up | Right);
			}
			checkPlayback();
			if(!walk) idle = pcm;
			else {
				// The resampler's starting phase can differ after a reload.
				// Compare energy over five frames, not individual samples.
				// A splash can also replace an existing DSP voice.
				constexpr size_t window = 7340;
				auto energy = [](const std::vector<int16_t>& audio, size_t block) {
					double sum = 0;
					for(size_t i = block * window; i < (block + 1) * window; ++i)
						sum += double(audio.at(i)) * audio[i];
					return sum;
				};
				for(size_t block : {1, 5, 7, 9, 11, 13}) {
					double baseline = energy(idle, block);
					double change = std::abs(energy(pcm, block) - baseline) / std::max(1.0, baseline);
					std::printf("River block %zu energy change %.5f\n", block, change);
					bool splash = block == 5 || block == 9 || block == 13;
					if(splash ? change < 0.015 : change > 0.012)
						throw std::runtime_error("Unexpected river effects");
				}
			}
			retro_unload_game();
		}
	}

	// Run through effects and the next transfer with analysis disabled.
	load("400", menu);
	capture = true;
	int length = game == "ff4" ? 2560 : 700;
	for(int i = 0; i < length; ++i)
		step(i < 3 ? Toggle : i % 20 < 3 ? A : i % 40 == 10 ? Start : 0);
	checkPlayback();
	if(pcm.size() < 100000 || std::none_of(pcm.end() - 100000, pcm.end(), [](int16_t x) { return x != 0; }))
		throw std::runtime_error("No audio after transition");
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS profile reuse, clocks, state and fast playback");
}
