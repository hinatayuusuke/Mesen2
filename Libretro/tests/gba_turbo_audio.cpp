// Usage: gba_turbo_audio game.gba gba_bios.bin fresh-output-directory
#include "audio_test_host.h"
#include "audio_similarity.h"
#include <fstream>

static bool analyze = true, playback = false;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static constexpr unsigned Advance = (1u << RETRO_DEVICE_ID_JOYPAD_A) | (1u << RETRO_DEVICE_ID_JOYPAD_START);

static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto v = static_cast<retro_variable*>(data);
		if(!strcmp(v->key, "mesen_gba_skip_boot_screen") || !strcmp(v->key, "mesen_gba_disable_frame_skipping")) {
			v->value = "enabled";
		} else if(!strcmp(v->key, "mesen2_turbo_auto_analysis")) {
			v->value = analyze ? "enabled" : "disabled";
		} else if(!strcmp(v->key, "mesen2_turbo_normal_speed_audio")) {
			v->value = playback ? "enabled" : "disabled";
		} else {
			return environment(cmd, data);
		}
		return true;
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

static double takeLevel()
{
	if(pcm.empty()) throw std::runtime_error("Missing audio samples");
	double total = 0;
	for(int sample : pcm) total += std::abs(sample);
	double level = total / pcm.size();
	pcm.clear();
	return level;
}

int main(int argc, char** argv)
{
	if(argc != 4 || fs::file_size(argv[2]) != 16384) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[3]);
	char code[5] = {};
	std::ifstream input(rom, std::ios::binary);
	if(!input.seekg(0xAC).read(code, 4)) return 2;
	// Game codes are only used by the test to select a stable music scene.
	struct Scene { const char* Code; int Frames; int InputUntil; };
	const Scene scenes[] = {
		{"BPEJ", 870, 500}, {"BPRJ", 760, 500}, {"BE8J", 760, 500},
		{"AFEJ", 1050, 920}, {"BZ5J", 1050, 920}, {"AGSJ", 1100, 0}, {"A3UJ", 760, 500},
		// Group 1. Let the FE7 intro run uninterrupted. Advancing to
		// the dialogue too early yields a silent reference.
		{"AGFJ", 800, 500}, {"BZ6J", 800, 500}, {"BZ4J", 800, 500},
		{"AE7J", 1000, 0}, {"AXVJ", 800, 500}, {"AFXJ", 800, 500},
		{"ATOJ", 800, 500}, {"ASBJ", 800, 500},
		// Group 2. Avoid the opening transition in Gyakuten Saiban 3 and the silent
		// name-entry screen in Tales. Use the uninterrupted opening there.
		{"A6BJ", 800, 500}, {"A3JJ", 1800, 500}, {"BMGJ", 800, 500},
		{"AMTJ", 800, 500}, {"AB4J", 800, 500}, {"AN8J", 3400, 0},
		{"BYUJ", 800, 500},
		// Group 3. Leave the opening music uninterrupted in both
		// Brownie Brown games, including the two pitched PCM timers.
		{"AMVJ", 1500, 0}, {"A88J", 800, 500}, {"AVSJ", 800, 0},
		// Group 4. Skip Oriental Blue's opening fade for the steady
		// music comparison. Leave Oukoku Geist's opening uninterrupted.
		{"AORJ", 800, 500}, {"AECJ", 1050, 0}
	};
	auto scene = std::find_if(std::begin(scenes), std::end(scenes),
		[&](auto& entry) { return !strcmp(entry.Code, code); });
	if(scene == std::end(scenes)) return 2;
	initHost(root);
	retro_set_environment(options);
	fs::copy_file(argv[2], root / "gba_bios.bin");
	start(rom, root, "200");
	for(int i = 0; i < scene->Frames; ++i) step(i > 80 && i < scene->InputUntil && i % 45 < 3 ? Advance : 0);
	auto state = save();
	retro_unload_game();
	fs::path zip;
	for(const auto& file : fs::directory_iterator(root / "TurboAudio")) {
		if(file.path().extension() == ".zip") zip = file.path();
	}
	if(zip.empty()) throw std::runtime_error("Analysis did not save a profile");
	auto modified = fs::last_write_time(zip);

	// Start with a cached profile and reset the playback bus on load.
	playback = true;
	analyze = false;
	std::vector<int16_t> reference;
	std::vector<uint8_t> doubleState;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		start(rom, root, rate);
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
		for(int i = 0; i < 30; i++) step();
		unsigned percent = std::stoul(rate);
		capture = true;
		for(int i = 0; i < 320; ++i) step(i < 3 && percent > 100 ? Toggle : 0);
		capture = false;
		if(percent == 100) {
			reference = pcm;
			for(int i = 0; i < 320; i++) step();
			doubleState = save();
		} else {
			if(!active || fallback || pcm.size() != 2 * size_t(320 * 44100.0 / 59.72750056960583))
				throw std::runtime_error("Playback interruption or sample count mismatch");
			double left = similarity(reference, pcm);
			double right = similarity(reference, pcm, true);
			std::printf("%s %s%% music similarity L %.6f R %.6f\n", code, rate, left, right);
			std::fflush(stdout);
			if(!(left >= 0.98 && right >= 0.98)) throw std::runtime_error("Unexpected music timing");
			if(percent == 200 && save() != doubleState) throw std::runtime_error("Game state changed");
		}
		retro_unload_game();
	}

	// Exercise game commands under acceleration, release and re-engage
	// turbo, then restore a different scene while still running fast.
	start(rom, root, "200");
	if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	capture = true;
	for(int i = 0; i < 360; i++) {
		step((i == 0 || i == 160 || i == 200 ? Toggle : 0) | (i % 45 < 3 ? Advance : 0));
	}
	if(!active || std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; }))
		throw std::runtime_error("Missing playback under input");
	if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Reload failed");
	pcm.clear();
	for(int i = 0; i < 100; ++i) step();
	if(std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; }))
		throw std::runtime_error("Silent playback after reload");
	retro_unload_game();
	// Check playback across the Fusion DMA fill and group 3 scene
	// changes. Only measure group 3 after the initial fade so the
	// outgoing song cannot hide a silent replacement.
	bool group3 = !strcmp(code, "AMVJ") || !strcmp(code, "AVSJ") || !strcmp(code, "A88J");
	if(!strcmp(code, "AMTJ") || group3) {
		start(rom, root, "400");
		for(int i = 0; i < (group3 ? 900 : 1130); i++) step();
		capture = true;
		for(int i = 0; i < (group3 ? 600 : 320); i++) {
			if(i == 400) pcm.clear();
			step((i == 0 ? Toggle : 0) | (i >= 360 && i % 60 < 2 ? Advance : 0));
		}
		if(!active || fallback || std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; }))
			throw std::runtime_error("Audio transition dropped playback");
		retro_unload_game();
	}
	if(!strcmp(code, "AORJ")) {
		// Compare mean absolute samples before and near the end of
		// the opening fade. The next song starts at game frame 2280.
		start(rom, root, "400");
		for(int i = 0; i < 2100; i++) step();
		capture = true;
		step(Toggle);
		auto until = [frame = 1](int end) mutable {
			while(frame < end) { step(); ++frame; }
			return takeLevel();
		};
		until(33);
		double before = until(38);
		until(43);
		double fading = until(47);
		until(67);
		double next = until(100);
		if(!active || fallback || before < 1 || fading > before * 0.6 || next < before * 0.5)
			throw std::runtime_error("Opening fade did not finish before song change");
		retro_unload_game();
	}
	if(!strcmp(code, "AECJ")) {
		// An explicit stop of all players precedes a new song. Both
		// the silent gap and the return of music matter here.
		start(rom, root, "400");
		for(int i = 0; i < 1080; i++) step();
		capture = true;
		for(int i = 0; i < 600; i++) {
			step((i == 0 ? Toggle : 0) | (i >= 320 && (i-320) % 60 < 2 ? Advance : 0));
			if(i == 424 || i == 549) pcm.clear();
			if(i == 499 && takeLevel() > 1) throw std::runtime_error("Players did not stop");
		}
		if(!active || fallback || takeLevel() < 1) throw std::runtime_error("Missing song after stop");
		retro_unload_game();
	}
	if(fs::last_write_time(zip) != modified) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	fs::remove(root / "gba_bios.bin");
	std::puts("PASS clocks, state, cache reuse, toggles and recovery");
}
