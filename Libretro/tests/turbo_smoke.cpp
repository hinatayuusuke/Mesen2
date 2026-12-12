// Standalone libretro frontend. No external game or firmware required.
// Run in an empty test directory. The small NROM counts vblanks at RAM $00.
#include "libretro.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

static std::string folder, speed = "250", button = "X";
static bool enabled = true, dirty = false, masks = false;
static unsigned pad, polls, videos, samples;
static int toggle = -1;

static bool environment(unsigned cmd, void* data)
{
	switch(cmd) {
		case RETRO_ENVIRONMENT_SET_MESSAGE:
			std::fprintf(stderr, "%s\n", static_cast<retro_message*>(data)->msg);
			return true;
		case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
			*static_cast<const char**>(data) = folder.c_str();
			return true;
		case RETRO_ENVIRONMENT_GET_INPUT_BITMASKS: return masks;
		case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
			*static_cast<unsigned*>(data) = 2;
			return true;
		case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
		case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT: return true;
		case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
			toggle = -1;
			for(auto p = static_cast<retro_input_descriptor*>(data); p->description; p++) {
				if(std::strcmp(p->description, "NES Turbo Toggle") == 0) {
					assert(p->port == 0 && toggle == -1);
					toggle = p->id;
				}
			}
			return true;
		case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
			*static_cast<bool*>(data) = dirty;
			dirty = false;
			return true;
		case RETRO_ENVIRONMENT_GET_VARIABLE: {
			auto v = static_cast<retro_variable*>(data);
			std::string key(v->key);
			if(key == "mesen2_turbo_enabled") v->value = enabled ? "enabled" : "disabled";
			else if(key == "mesen2_turbo_button") v->value = button.c_str();
			else if(key == "mesen2_turbo_multiplier") v->value = speed.c_str();
			else if(key == "mesen_audio_sample_rate") v->value = "48000";
			else return false;
			return true;
		}
		default: return false;
	}
}

static void poll() { polls++; }
static int16_t input(unsigned port, unsigned dev, unsigned, unsigned id)
{
	if(port || dev != RETRO_DEVICE_JOYPAD) return 0;
	if(id == RETRO_DEVICE_ID_JOYPAD_MASK) return int16_t(pad);
	return id < 16 && (pad & (1u << id));
}
static void video(const void* data, unsigned w, unsigned h, size_t pitch)
{
	assert(data && w && h && pitch >= w * 4);
	videos++;
}
static size_t audio(const int16_t*, size_t n)
{
	samples += unsigned(n);
	return n;
}

int main(int argc, char**)
{
	masks = argc > 1;
	auto dir = std::filesystem::current_path() / (masks ? "mask-test" : "button-test");
	assert(std::filesystem::create_directory(dir));
	folder = dir.u8string();
	auto file = dir / std::filesystem::u8path(masks ? u8"動作確認.nes" : "counter.nes");
	auto path = file.u8string();
	std::vector<uint8_t> rom(16 + 16384 + 8192);
	const uint8_t header[] = { 'N', 'E', 'S', 0x1A, 1, 1 };
	// SEI / LDA #$80 / STA $2000 / JMP $8006. NMI increments the counter.
	const uint8_t code[] = { 0x78,0xa9,0x80,0x8d,0x00,0x20,0x4c,0x06,0x80,0xe6,0x00,0x40 };
	const uint8_t vectors[] = { 9,0x80,0,0x80,11,0x80 };
	std::copy(std::begin(header), std::end(header), rom.begin());
	std::copy(std::begin(code), std::end(code), rom.begin()+16);
	std::copy(std::begin(vectors), std::end(vectors), rom.begin()+16+16384-6);
	std::ofstream(file, std::ios::binary).write(reinterpret_cast<char*>(rom.data()), rom.size());
	assert(std::filesystem::file_size(file) == rom.size());
	retro_set_environment(environment);
	retro_set_input_poll(poll);
	retro_set_input_state(input);
	retro_set_video_refresh(video);
	retro_set_audio_sample_batch(audio);
	retro_init();
	retro_game_info game{path.c_str(), rom.data(), rom.size(), nullptr};
	assert(retro_load_game(&game));
	retro_system_av_info av{};
	retro_get_system_av_info(&av);
	auto ram = static_cast<uint8_t*>(retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM));
	assert(ram && toggle == RETRO_DEVICE_ID_JOYPAD_X);
	for(int i = 0; i < 12; i++) retro_run();
	auto check = [&](unsigned buttons, unsigned frames) {
		pad = buttons;
		auto before = ram[0];
		polls = videos = samples = 0;
		for(int i = 0; i < 20; i++) retro_run();
		assert(uint8_t(ram[0] - before) == frames);
		assert(polls == 20 && videos == 20);
		assert(std::abs(samples - 20 * av.timing.sample_rate / av.timing.fps) < 5);
	};
	check(0, 20);
	check(1u << toggle, 50);
	check(0, 50);
	for(auto value : {"100", "150", "200", "250", "300", "400"}) {
		speed = value;
		dirty = true;
		check(0, std::stoi(speed) / 5);
	}
	check(1u << toggle, 20);
	button = "R3";
	dirty = true;
	check(0, 20);
	assert(toggle == RETRO_DEVICE_ID_JOYPAD_R3);
	check(1u << RETRO_DEVICE_ID_JOYPAD_X, 20);
	check(1u << toggle, 80);
	std::vector<uint8_t> state(retro_serialize_size());
	assert(retro_serialize(state.data(), state.size()));
	auto saved = ram[0];
	check(0, 80);
	assert(retro_unserialize(state.data(), state.size()));
	assert(ram[0] == saved);
	enabled = false;
	dirty = true;
	check(0, 20);
	assert(toggle == -1);
	check(1u << RETRO_DEVICE_ID_JOYPAD_R3, 20);
	retro_reset();
	retro_unload_game();
	retro_deinit();
	std::puts("PASS: speed, toggle, remapping, audio, video, input, state, reset and shutdown");
}
