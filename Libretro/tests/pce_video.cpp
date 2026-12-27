// ROM-free libretro regression. Pass a new temporary directory.
#include "audio_test_host.h"
#include <cassert>
#include <cmath>
#include <fstream>

static bool legacy, square, fixed, dirty, manual, aspectVisible, displayVisible, registered;
static retro_core_options_update_display_callback_t updateDisplay;
static const char* edges[] = { "mesen_overscan_left", "mesen_overscan_right", "mesen_overscan_up", "mesen_overscan_down" };
static bool cropVisible[4];

static void checkMenu()
{
	for(bool visible : cropVisible) assert(visible == legacy);
}
static retro_game_geometry geometry;
static unsigned notifications, videos;
static std::vector<uint32_t> image;

static bool options(unsigned cmd, void* data)
{
	switch(cmd) {
		case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_UPDATE_DISPLAY_CALLBACK:
			updateDisplay = static_cast<retro_core_options_update_display_callback*>(data)->callback;
			return true;
		case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
			for(auto d = static_cast<retro_core_options_v2*>(data)->definitions; d->key; ++d) {
				if(!strcmp(d->key, "mesen_pce_display")) {
					assert(!strcmp(d->default_value, "standard"));
					assert(!strcmp(d->values[1].value, "legacy"));
					registered = true;
				}
			}
			return true;
		case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_DISPLAY: {
			auto d = static_cast<retro_core_option_display*>(data);
			if(!strcmp(d->key, "mesen_pce_display")) displayVisible = d->visible;
			if(!strcmp(d->key, "mesen_aspect_ratio")) aspectVisible = d->visible;
			for(unsigned i = 0; i < 4; ++i) {
				if(!strcmp(d->key, edges[i])) cropVisible[i] = d->visible;
			}
			return true;
		}
		case RETRO_ENVIRONMENT_GET_VARIABLE: {
			auto v = static_cast<retro_variable*>(data);
			if(!strcmp(v->key, "mesen_pce_display")) v->value = legacy ? "legacy" : "standard";
			else if(!strcmp(v->key, "mesen_aspect_ratio")) v->value = square ? "pixel_perfect" : "auto";
			else if(!strcmp(v->key, "mesen_pce_force_fixed_resolution")) v->value = fixed ? "enabled" : "disabled";
			else if(!strcmp(v->key, "mesen_overscan_left")) v->value = manual ? "16px" : "None";
			else if(!strcmp(v->key, "mesen_overscan_down")) v->value = manual ? "4px" : "None";
			else if(!strcmp(v->key, "mesen_ntsc_filter")) v->value = "Composite (Blargg)";
			else return environment(cmd, data);
			return true;
		}
		case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
			*static_cast<bool*>(data) = dirty;
			dirty = false;
			return true;
		case RETRO_ENVIRONMENT_SET_GEOMETRY:
			geometry = *static_cast<retro_game_geometry*>(data);
			++notifications;
			return true;
		default: return environment(cmd, data);
	}
}

// Change the border colour continuously to detect off-by-one crops and
// incorrect pitch. Mode 3 alternates clocks several times per frame.
static void load(const fs::path& root, unsigned mode)
{
	const auto path = root / ("clock" + std::to_string(mode) + ".pce");
	std::vector<uint8_t> rom = {
		0x78, 0xd4, 0xa9, 0xff, 0x53, 0x01, // SEI, CSH, map I/O
		0xa9, uint8_t(mode & 3), 0x8d, 0x00, 0x04,
		0x03, 10, 0x13, 2, 0x23, 5, // HDS=5, starts at dot 80 in 7 MHz mode
		0x03, 11, 0x13, 39, 0x23, 5, // HDW=39 (320 pixels)
		0x9c, 2, 4, 0x9c, 3, 4, 0x9c, 4, 4, 0x9c, 5, 4, // black backdrop
		0xa9, 0, 0x8d, 2, 4, 0xa9, 1, 0x8d, 3, 4,
		0x9c, 5, 4, 0x9c, 2, 4, // clear bit 8 of the border colour
		0xa2, 0, 0xe8, 0x8e, 4, 4, 0x80, 0xfa
	};
	if(mode == 3) {
		rom.resize(11);
		rom.insert(rom.end(), {0x9c, 2, 4, 0xa9, 1, 0x8d, 3, 4, 0x9c, 4, 4, 0x9c, 5, 4, 0xa9, 1});
		rom.insert(rom.end(), {0xa2, 0, 0xca, 0xd0, 0xfd, 0x49, 2, 0x8d, 0, 4, 0x80, 0xf4});
	} else if(mode == 4) {
		// Hold each clock for several frames, including mid-frame switches.
		rom.resize(23);
		for(uint8_t clock : {0, 1, 2, 0}) {
			rom.insert(rom.end(), {0xa9, clock, 0x8d, 0, 4,
				0xa0, 0, 0xa2, 0, 0xca, 0xd0, 0xfd, 0x88, 0xd0, 0xf8});
		}
		rom.insert(rom.end(), {0x80, 0xfe});
	}
	rom.resize(8192);
	rom[8191] = 0xe0;
	std::ofstream(path, std::ios::binary).write(reinterpret_cast<char*>(rom.data()), rom.size());
	start(path.string(), root, "200");
	assert(registered && displayVisible && aspectVisible && updateDisplay);
	checkMenu();
	retro_system_av_info info = {};
	retro_get_system_av_info(&info);
	geometry = info.geometry;
	assert(geometry.max_width >= 1168 && geometry.max_height >= 968);
	notifications = videos = 0;
}

static void check(unsigned w, unsigned h)
{
	assert(geometry.base_width == w && geometry.base_height == h);
	assert(std::abs(geometry.aspect_ratio - (square ? float(w) / h : 4.0f / 3)) < 1e-6f);
	checkMenu();
}

int main(int argc, char** argv)
{
	if(argc != 2) return 2;
	auto root = fs::absolute(argv[1]);
	initHost(root);
	retro_set_environment(options);
	retro_set_video_refresh([](const void* data, unsigned w, unsigned h, size_t pitch) {
		check(w, h); // geometry notification must precede the video callback
		assert(pitch == w * 4 && w <= geometry.max_width && h <= geometry.max_height);
		auto pixels = static_cast<const uint32_t*>(data);
		image.assign(pixels, pixels + w * h);
		++videos;
	});
	for(unsigned mode : {0u, 1u, 2u, 3u}) {
		const unsigned widths[] = {256, 320, 512, 1024};
		const unsigned full[] = {292, 389, 584, 1168};
		const unsigned left[] = {18, 32, 36, 72};
		unsigned w = widths[mode], h = mode == 3 ? 960 : 240;
		legacy = false;
		square = mode != 0;
		load(root, mode);
		check(256, 240);
		retro_run();
		if(mode == 3) check(256, 240); // lossless power-on frame
		for(int i = 1; i < 4; ++i) retro_run();
		check(w, h);
		assert(videos == 4 && notifications == (mode ? 1u : 0u));
		auto cropped = image;
		square = !square;
		dirty = true;
		retro_run();
		check(w, h);
		assert(notifications == (mode ? 2u : 1u));
		legacy = dirty = true;
		retro_run();
		check(full[mode], mode == 3 ? 968 : 242);
		retro_unload_game();
		if(mode == 3) continue;
		load(root, mode);
		check(292, 242);
		for(int i = 0; i < 4; ++i) retro_run();
		check(full[mode], 242);
		assert(*std::min_element(image.begin(), image.end()) != *std::max_element(image.begin(), image.end()));
		for(unsigned y = 0; y < h; ++y) {
			assert(std::equal(cropped.begin() + w * y, cropped.begin() + w * (y + 1),
				image.begin() + full[mode] * (y + 1) + left[mode]));
		}
		retro_unload_game();
	}
	legacy = false;
	square = true;
	load(root, 4);
	std::vector<unsigned> clocks;
	for(int i = 0; i < 20; ++i) {
		retro_run();
		if(geometry.base_height == 240 && (clocks.empty() || clocks.back() != geometry.base_width)) {
			clocks.push_back(geometry.base_width);
		}
	}
	assert((clocks == std::vector<unsigned>{256, 320, 512, 256}));
	retro_unload_game();

	legacy = manual = square = true;
	load(root, 0);
	check(276, 238);
	retro_run();
	check(276, 238);
	// Switch twice while paused, before the next variable poll.
	for(bool selection : {false, true}) {
		legacy = selection;
		bool changed = updateDisplay();
		assert(changed);
		checkMenu();
		changed = updateDisplay();
		assert(!changed);
	}
	legacy = false;
	dirty = true;
	retro_run();
	check(256, 240);
	fixed = dirty = true;
	retro_run();
	check(1024, 960);
	legacy = dirty = true;
	retro_run();
	check(1104, 952);
	retro_unload_game();
	load(root, 0);
	check(1104, 952);
	retro_run();
	check(1104, 952);
	retro_unload_game();
	retro_deinit();
	puts("PASS: PCE startup, aspect, exact crop, dynamic, mixed, fixed and legacy display");
}
