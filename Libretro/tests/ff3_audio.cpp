// Optional Linux regression test. Supply the Japanese FFIII ROM and a new scratch directory.
// Run from the repository root, after building the core:
// g++ -std=c++17 -ILibretro Libretro/tests/ff3_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o ff3_audio
// ./ff3_audio /path/to/ff3.nes "$(mktemp -d)/ff3"
#include "audio_test_host.h"

int main(int argc, char** argv)
{
	if(argc != 3) return 2;
	const auto rom = fs::absolute(argv[1]).string();
	const auto root = fs::absolute(argv[2]);
	const auto profile = fs::path("TurboAudio") / "31A8397A4C33833AA8EEAA0E150E8F6F562FFD16.zip";
	initHost(root);
	start(rom, root, "200");
	for(int i = 0; i < 6000 && !fs::exists(root / profile); i++) retro_run();
	retro_unload_game();
	if(!fs::exists(root / profile)) throw std::runtime_error("No FFIII intro profile");

	constexpr unsigned A = 1 << RETRO_DEVICE_ID_JOYPAD_A, right = 1 << RETRO_DEVICE_ID_JOYPAD_RIGHT;
	for(auto rate : {"200", "400"}) {
		std::vector<int16_t> idle;
		for(auto scene : {"idle", "name", "battle"}) {
			// Start every scenario from the same intro-only profile, with no saved game.
			auto dir = root / (std::string(scene) + rate);
			fs::create_directories(dir / profile.parent_path());
			fs::copy_file(root / profile, dir / profile);
			start(rom, dir, rate);
			bool battle = !std::strcmp(scene, "battle");
			for(int i = 0; i < (battle ? 2550 : 463); i++) {
				pad = i >= 30 && i < 33 ? 1 << RETRO_DEVICE_ID_JOYPAD_START : 0;
				if(battle && i >= 145 && i < 1405 && (i - 145) % 14 < 3) {
					pad = (i - 145) / 14 % 9 == 8 ? right : A;
				}
				if(!battle && ((i >= 190 && i < 193) || (i >= 370 && i < 373 && !std::strcmp(scene, "name")))) pad = A;
				if(i == (battle ? 1950 : 310)) pad = 1 << RETRO_DEVICE_ID_JOYPAD_R3;
				capture = i >= (battle ? 1950 : 370);
				retro_run();
			}
			retro_unload_game();
			if(!active || fallback || pcm.empty() || std::all_of(pcm.begin(), pcm.end(), [](auto x) { return !x; }))
				throw std::runtime_error("Expected continuous compensated audio");
			if(!std::strcmp(scene, "idle")) idle = pcm;
			if(!std::strcmp(scene, "name") && (pcm.size() != idle.size() || pcm == idle))
				throw std::runtime_error("Missing name entry sound");
			std::printf("PASS %s %s%%\n", scene, rate);
		}
	}
	retro_deinit();
}
