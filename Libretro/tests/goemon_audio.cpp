// Optional Linux test. Supply the Japanese Rev 1 image. No game data is embedded.
// Build from the repository root after building the libretro core.
// g++ -std=c++17 -ILibretro Libretro/tests/goemon_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o goemon_audio
// ./goemon_audio /path/to/goemon.nes "$(mktemp -d)/goemon"
#include "audio_test_host.h"
#include <array>

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;

static unsigned route(int frame)
{
	// Start a new game, advance text, cross the east bridge and leave town.
	if(frame >= 90 && frame <= 5702 && frame % 30 < 3) return frame % 60 < 3 ? A : Start;
	if(frame >= 5920 && frame < 5923) return A;
	if(frame < 6200) return 0;
	constexpr unsigned right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
	constexpr unsigned down = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
	constexpr unsigned left = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
	if(frame < 7100) return right;
	if(frame < 7118) return down;
	if(frame < 8000) return right;
	if(frame < 8010) return left;
	if(frame < 8950) return down;
	if(frame < 9300) return right;
	if(frame < 9650) return 1u << RETRO_DEVICE_ID_JOYPAD_UP;
	return left;
}

static void checkAudio()
{
	if(!active || fallback || pcm.empty() || std::all_of(pcm.begin(), pcm.end(), [](auto x) { return !x; })) {
		throw std::runtime_error("Missing or interrupted compensation");
	}
}

int main(int argc, char** argv)
{
	if(argc != 3) return 2;
	const auto rom = fs::absolute(argv[1]).string();
	const auto root = fs::absolute(argv[2]);
	const auto profile = fs::path("TurboAudio") / "CA3B8B14DA6DF2550D6A99A2BC70C707F0989599.zip";
	initHost(root);
	start(rom, root, "200");
	for(int i = 0; i < 10150; i++) {
		pad = route(i);
		retro_run();
	}
	std::vector<uint8_t> battle(retro_serialize_size());
	if(!retro_serialize(battle.data(), battle.size())) throw std::runtime_error("State save failed");
	retro_unload_game();
	if(!fs::exists(root / profile)) throw std::runtime_error("Missing VRC2c profile");

	for(auto rate : {"150", "200", "250", "300", "400"}) {
		const auto dir = root / rate;
		fs::create_directories(dir / profile.parent_path());
		fs::copy_file(root / profile, dir / profile);
		std::vector<int16_t> idle;
		for(bool move : {false, true}) {
			start(rom, dir, rate);
			for(int i = 0; i < 440; ++i) {
				pad = i < 190 ? route(i) : 0;
				if(i == 250) pad = Toggle;
				if(move && i >= 320 && i < 323) pad = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
				capture = i >= 320;
				retro_run();
			}
			checkAudio();
			if(!move) idle = pcm;
			else if(pcm.size() != idle.size() || pcm == idle) throw std::runtime_error("Missing cursor sound");
			retro_unload_game();
		}

		start(rom, dir, rate);
		if(!retro_unserialize(battle.data(), battle.size())) throw std::runtime_error("State load failed");
		// Hold the battle menu, then issue attacks through the victory music.
		const int speedPercent = std::stoi(rate);
		for(int i = 0; i < 60 + 2240 * 100 / speedPercent; ++i) {
			pad = i == 60 ? Toggle : 0;
			for(int t = 150; t <= 1900; t += 18) {
				int press = 60 + (t - 60) * 100 / speedPercent;
				if(i == press || i == press + 1) pad = A;
			}
			capture = i >= 60;
			retro_run();
		}
		checkAudio();
		retro_unload_game();
		std::printf("PASS %s%% cursor and battle audio\n", rate);
		std::fflush(stdout);
	}
	retro_deinit();
}
