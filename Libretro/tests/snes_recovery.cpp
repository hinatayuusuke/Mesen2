// Exercise read-only cache handling and correction in separate sessions.
#include "audio_test_host.h"
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;

static bool analyze = false;
static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto* v = static_cast<retro_variable*>(data);
		if(!std::strcmp(v->key, "mesen2_turbo_auto_analysis")) {
			v->value = analyze ? "enabled" : "disabled";
			return true;
		}
	}
	return environment(cmd, data);
}

int main(int argc, char** argv)
{
	if(argc != 4) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	auto fixture = fs::absolute(argv[3]);
	initHost(root);
	retro_set_environment(options);
	fs::create_directory(root / "TurboAudio");
	auto zip = root / "TurboAudio" / fixture.filename();
	fs::copy_file(fixture, zip);
	auto timestamp = fs::last_write_time(zip);
	for(int pass = 0; pass < 3; ++pass) {
		analyze = pass == 1;
		start(rom, root, "200");
		for(int i = 0; i < 1050; ++i) {
			int k = (i - 105) % 69;
			pad = i >= 930 && i < 933 ? Start : i < 105 || i >= 315 ? 0 :
				k < 3 ? Start : k >= 31 && k < 34 ? A : 0;
			retro_run();
		}
		if(pass == 2) {
			for(int i = 0; i < 180; ++i) {
				pad = i < 3 ? (1u << RETRO_DEVICE_ID_JOYPAD_R3) :
					i >= 40 && i < 43 ? (1u << RETRO_DEVICE_ID_JOYPAD_RIGHT) :
					i >= 100 && i < 103 ? (1u << RETRO_DEVICE_ID_JOYPAD_LEFT) : 0;
				retro_run();
			}
			if(!active || fallback) throw std::runtime_error("Recovered profile unstable");
		}
		retro_unload_game();
		if(!analyze && fs::last_write_time(zip) != timestamp) throw std::runtime_error("Read-only cache changed");
		timestamp = fs::last_write_time(zip);
	}
	retro_deinit();
	std::puts("PASS read-only cache, automatic recovery and relaunch");
}
