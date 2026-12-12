// Optional Linux regression test. Supply the Japanese FFIII ROM and a new scratch directory.
// Run from the repository root, after building the core:
// g++ -std=c++17 -ILibretro Libretro/tests/ff3_audio.cpp -L. -l:mesen2_turbo_libretro.so -Wl,-rpath,'$ORIGIN' -o ff3_audio
// ./ff3_audio /path/to/ff3.nes "$(mktemp -d)/ff3"
#include "libretro.h"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace fs = std::filesystem;
static std::string folder;
static const char* speed;
static unsigned pad;
static bool active, fallback, capture;
static std::vector<int16_t> pcm;

static void logMessage(retro_log_level, const char* format, ...)
{
	char message[1024];
	va_list args;
	va_start(args, format);
	std::vsnprintf(message, sizeof(message), format, args);
	va_end(args);
	if(std::strstr(message, "normal-speed driver active")) active = true;
	if(std::strstr(message, "native audio fallback")) fallback = true;
}

static bool environment(unsigned cmd, void* data)
{
	switch(cmd) {
		case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
			static_cast<retro_log_callback*>(data)->log = logMessage;
			return true;
		case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
			*static_cast<const char**>(data) = folder.c_str();
			return true;
		case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS:
		case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: return true;
		case RETRO_ENVIRONMENT_GET_VARIABLE: {
			auto v = static_cast<retro_variable*>(data);
			if(!std::strcmp(v->key, "mesen2_turbo_multiplier")) v->value = speed;
			else if(!std::strcmp(v->key, "mesen_audio_sample_rate")) v->value = "44100";
			else if(!std::strcmp(v->key, "mesen_palette")) v->value = "Default";
			else return false;
			return true;
		}
		default: return false;
	}
}

static void start(const std::string& path, const fs::path& dir, const char* rate)
{
	folder = dir.string();
	speed = rate;
	pad = 0;
	active = fallback = capture = false;
	pcm.clear();
	retro_game_info game{path.c_str(), nullptr, 0, nullptr};
	if(!retro_load_game(&game)) throw std::runtime_error("ROM load failed");
}

int main(int argc, char** argv)
{
	if(argc != 3) return 2;
	const auto rom = fs::absolute(argv[1]).string();
	const auto root = fs::absolute(argv[2]);
	const auto profile = fs::path("TurboAudio") / "31A8397A4C33833AA8EEAA0E150E8F6F562FFD16.zip";
	if(!fs::create_directory(root)) throw std::runtime_error("Expected a new directory");
	folder = root.string();
	speed = "200";
	retro_set_environment(environment);
	retro_set_input_poll([]() {});
	retro_set_input_state([](unsigned port, unsigned dev, unsigned, unsigned id) -> int16_t {
		return !port && dev == RETRO_DEVICE_JOYPAD && id == RETRO_DEVICE_ID_JOYPAD_MASK ? int16_t(pad) : 0;
	});
	retro_set_video_refresh([](const void*, unsigned, unsigned, size_t) {});
	retro_set_audio_sample_batch([](const int16_t* data, size_t n) {
		if(capture) pcm.insert(pcm.end(), data, data + n * 2);
		return n;
	});
	retro_init();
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
