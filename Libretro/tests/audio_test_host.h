#pragma once
// Minimal libretro frontend shared by the optional audio regression tests.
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

static void initHost(const fs::path& root)
{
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
}
