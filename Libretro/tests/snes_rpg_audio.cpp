#include "audio_test_host.h"
#include "audio_similarity.h"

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
	if(argc != 4) return 2;
	std::string game = argv[1];
	auto rom = fs::absolute(argv[2]).string();
	auto root = fs::absolute(argv[3]);
	initHost(root);
	retro_set_environment(options);

	// Advance the introduction with Start/A or leave the title running.
	// Each stop provides a scene with music and no timed transition.
	struct Scene { const char* Key; int Frames; bool Advance; };
	const Scene scenes[] = {
		{"bak", 1210, true}, {"ben", 500, false},
		{"law", 1490, true}, {"ogre", 900, true},
		{"eln", 520, false}, {"est", 1050, true},
		{"oni", 1440, true}, {"len", 2350, false},
		{"len2", 470, false}, {"live", 410, true},
		{"metal", 850, false}, {"ark", 1080, false},
	};
	auto scene = std::find_if(std::begin(scenes), std::end(scenes),
		[&](const Scene& test) { return game == test.Key; });
	if(scene == std::end(scenes)) return 2;
	auto buttons = [](int i) -> unsigned {
		int k = (i - 85) % 55;
		return i < 85 ? 0 : k < 3 ? Start : k >= 25 && k < 28 ? A : 0;
	};
	start(rom, root, "200");
	for(int i = 0; i < scene->Frames; ++i) step(scene->Advance && (game != "live" || i < 340) ? buttons(i) : 0);
	auto menu = save();
	retro_unload_game();
	if(!fs::is_directory(root / "TurboAudio")) throw std::runtime_error("No analysis profile generated");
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
		// The next scripted sound in Lennus starts at game frame 3444.
		// Keep the same musical passage at all speeds, including 4x.
		const int duration = game == "len" ? 260 : 320;
		std::vector<int16_t> reference;
		std::vector<uint8_t> atDouble;
		for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
			load(rate, state);
			for(int i = 0; i < 30; ++i) step();
			capture = true;
			unsigned speed = std::stoul(rate);
			for(int i = 0; i < duration; ++i) step(i < 3 && speed > 100 ? Toggle : 0);
			if(speed == 100) {
				reference = pcm;
				for(int i = 0; i < duration; ++i) step();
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

	compare(game.c_str(), menu);

	// Exercise a cold boot with a read-only profile and repeated input,
	// including song changes before and after the speed toggle.
	start(rom, root, "400");
	for(int i = 0; i < 1160; ++i) {
		step(buttons(i) | (i >= 570 && i < 573 ? Toggle : 0));
		if(i == 570) capture = true;
	}
	checkPlayback();
	if(std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; }))
		throw std::runtime_error("Silent playback");
	retro_unload_game();
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS profile reuse, clocks, state and fast playback");
}
