// Linux libretro regression. Supply Japanese FFV, Romancing Sa-Ga Rev 1
// and a new output directory. No ROM, SPC or save data is distributed.
#include "audio_test_host.h"
#include "audio_similarity.h"
#include <initializer_list>

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static constexpr unsigned Up = 1u << RETRO_DEVICE_ID_JOYPAD_UP;
static constexpr unsigned Down = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
static constexpr unsigned Right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
static constexpr unsigned Left = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
static bool analyze, playback, dirty, remap, exclusive, pixelPerfect;

static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE) {
		*static_cast<bool*>(data) = dirty;
		dirty = false;
		return true;
	}
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto* var = static_cast<retro_variable*>(data);
		if(!std::strcmp(var->key, "mesen_aspect_ratio")) {
			var->value = pixelPerfect ? "pixel_perfect" : "auto";
			return true;
		}
		if(!std::strcmp(var->key, "mesen2_turbo_button")) {
			var->value = remap ? "A" : "R3";
			return true;
		}
		if(!std::strcmp(var->key, "mesen2_turbo_toggle_exclusive")) {
			var->value = exclusive ? "enabled" : "disabled";
			return true;
		}
		if(!std::strcmp(var->key, "mesen2_turbo_auto_analysis")) {
			var->value = analyze ? "enabled" : "disabled";
			return true;
		}
		if(!std::strcmp(var->key, "mesen2_turbo_normal_speed_audio")) {
			var->value = playback ? "enabled" : "disabled";
			return true;
		}
	}
	return environment(cmd, data);
}

struct Press { unsigned at, key, length; };
static void run(unsigned frames, std::initializer_list<Press> keys = {})
{
	for(unsigned i = 0; i < frames; ++i) {
		pad = 0;
		for(const auto& key : keys) {
			if(i >= key.at && i < key.at + key.length) pad |= key.key;
		}
		retro_run();
	}
}

static void advanceText(unsigned count, unsigned first, unsigned interval, unsigned length)
{
	for(unsigned i = 0; i < count; ++i) {
		pad = i >= first && (i - first) % interval < length ? A : 0;
		retro_run();
	}
}

using State = std::vector<uint8_t>;
static State save()
{
	State state(retro_serialize_size());
	if(!retro_serialize(state.data(), state.size())) throw std::runtime_error("Save failed");
	return state;
}

static void check()
{
	if(!active || fallback || std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; })) {
		throw std::runtime_error("No continuous SPC playback");
	}
}

static void battle()
{
	// From the castle opening to the world map and Tycoon Meteorite.
	run(700);
	advanceText(11200, 50, 31, 4);
	advanceText(8800, 10, 34, 4);
	run(420, {{1,Right,24}, {26,Up,42}, {70,Right,310}});
	run(480, {{1,Up,21}, {23,Right,120}, {149,Up,240}});
	run(1450, {{10,A,3}, {90,Up,62}, {157,Left,28}, {192,Up,900}});
	run(330, {{1,Left,270}});
	run(1460, {{1,Up,30}, {33,Right,370}});
	run(1550, {{1,Up,36}, {39,Right,380}});
	run(800, {{1,Down,48}, {51,Right,104}, {158,Down,120}});
	run(1050, {{1,Left,53}, {56,Down,104}, {163,Right,138}, {305,Down,180}});
	// Switch before the battle music upload. Attack and dismiss results.
	capture = true;
	run(388, {{1,Right,27}, {30,Up,15}, {45,Toggle,3}, {88,Right,43}});
	check();
	pcm.clear();
	advanceText(1062, 0, 16, 2);
	check();
	std::puts("PASS FFV battle, attacks and music transfers");
}

static void test(const std::string& rom, const fs::path& dir, bool ff, bool full)
{
	fs::create_directories(dir);
	const auto zip = dir / "TurboAudio" / (ff ? "E937B54FFF99838E2E853697E4F559359AA91FD6.zip" :
		"6AB826E716869D4065307186A09925DDE7CD488D.zip");
	analyze = true;
	playback = false;
	start(rom, dir, "200");
	if(ff) {
		for(int i = 0; i < 2200; ++i) {
			pad = i >= 130 && i < 2160 && (i - 130) % 30 < 3 ? ((i - 130) % 60 < 3 ? Start : A) : 0;
			retro_run();
		}
	} else {
		run(520, {{130,Start,3}, {300,A,3}});
	}
	if(!fs::exists(zip) || active) throw std::runtime_error("Analysis-only mode failed");
	const State initial = save();
	const auto modified = fs::last_write_time(zip);
	retro_unload_game();
	analyze = false;
	playback = true;
	auto load = [&](const char* rate) {
		start(rom, dir, rate);
		if(!retro_unserialize(initial.data(), initial.size())) throw std::runtime_error("Restore failed");
	};

	std::vector<int16_t> reference, idle;
	State two;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		load(rate);
		unsigned factor = std::stoul(rate);
		run(30);
		capture = true;
		run(320, {{0, factor > 100 ? Toggle : 0, 3}});
		if(factor == 100) {
			reference = pcm;
			run(320);
			two = save();
		} else {
			check();
			double match = similarity(reference, pcm);
			std::printf("%s %s%% music similarity %.5f\n", ff ? "FFV" : "RS1", rate, match);
			if(match < 0.98) throw std::runtime_error("Unexpected music timing");
			if(factor == 200) {
				if(two != save()) throw std::runtime_error("Game state diverged at 2x");
				idle = pcm;
			}
		}
		retro_unload_game();
	}
	if(!ff) {
		remap = pixelPerfect = true;
		for(bool reserve : {true, false}) {
			exclusive = reserve;
			load("200");
			run(30);
			retro_system_av_info info = {};
			retro_get_system_av_info(&info);
			auto& geo = info.geometry;
			if(!geo.base_height || std::abs(geo.aspect_ratio - float(geo.base_width) / geo.base_height) > 0.0001f)
				throw std::runtime_error("Pixel Perfect geometry failed");
			capture = true;
			run(320, {{0,A,3}});
			check();
			if((save() == two) != reserve) throw std::runtime_error("Shared or exclusive A toggle failed");
			retro_unload_game();
		}
		remap = pixelPerfect = exclusive = false;
	}
	load("200");
	run(30);
	retro_system_av_info info = {};
	retro_get_system_av_info(&info);
	if(std::abs(info.geometry.aspect_ratio - 64.0f / 49.0f) > 0.0001f)
		throw std::runtime_error("Auto geometry changed");
	capture = true;
	run(320, {{0,Toggle,3}, {60,ff ? 0 : A,3}});
	check();
	if(!ff && pcm == idle) throw std::runtime_error("Missing menu sound");
	capture = false;
	playback = false;
	dirty = true;
	active = false;
	run(50);
	if(active) throw std::runtime_error("Playback disabled");
	analyze = playback = dirty = true;
	active = fallback = false;
	capture = true;
	pcm.clear();
	run(90);
	check();
	run(30, {{0,Toggle,3}});
	run(30, {{0,Toggle,3}});
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Unexpected profile rewrite");
	if(ff && full) {
		analyze = false;
		load("200");
		battle();
		retro_unload_game();
	}
}

int main(int argc, char** argv)
{
	if(argc != 4 && argc != 5) return 2;
	const bool ff = !std::strcmp(argv[1], "--ffv");
	const bool rs = !std::strcmp(argv[1], "--rs1");
	const bool battleTest = argc == 5 && !std::strcmp(argv[4], "--battle");
	if(argc == 5 && (!battleTest || rs)) return 2;
	const auto root = fs::absolute(argv[3]);
	initHost(root);
	retro_set_environment(options);
	if(!ff) test(fs::absolute(argv[2]).string(), root / "rs1", false, false);
	if(!rs) test(fs::absolute(argv[ff ? 2 : 1]).string(), root / "ffv", true, battleTest);
	retro_deinit();
	std::puts("PASS SNES clocks, game state, commands, analysis and profile reuse");
}
