// Usage: pce_turbo_audio game.pce fresh-output-directory
// Scene: run from power-on with no input for the five HuCards in TURBO-ja.md.
#include "audio_test_host.h"
#include "audio_similarity.h"
#include <array>

static bool analyze = true, playback = false, remap = false;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static constexpr unsigned Button = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Advance = Button | (1u << RETRO_DEVICE_ID_JOYPAD_B) | (1u << RETRO_DEVICE_ID_JOYPAD_START);

static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto v = static_cast<retro_variable*>(data);
		if(!strcmp(v->key, "mesen2_turbo_auto_analysis")) v->value = analyze ? "enabled" : "disabled";
		else if(!strcmp(v->key, "mesen2_turbo_normal_speed_audio")) v->value = playback ? "enabled" : "disabled";
		else if(!strcmp(v->key, "mesen2_turbo_button")) v->value = remap ? "A" : "R3";
		else if(!strcmp(v->key, "mesen2_turbo_toggle_exclusive")) v->value = remap ? "enabled" : "disabled";
		else return environment(cmd, data);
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

static bool silent()
{
	return std::none_of(pcm.begin(), pcm.end(), [](int16_t s) { return s != 0; });
}

int main(int argc, char** argv)
{
	if(argc != 3) return 2;
	auto rom = fs::absolute(argv[1]).string();
	auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);
	start(rom, root, "200");
	for(int i = 0; i < 250; ++i) step();
	auto state = save();
	auto restore = [&]() {
		if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Load failed");
	};
	retro_unload_game();
	fs::path profile;
	for(auto& entry : fs::directory_iterator(root / "TurboAudio")) {
		if(entry.path().extension() == ".zip") profile = entry.path();
	}
	if(profile.empty()) throw std::runtime_error("No verified driver");
	auto modified = fs::last_write_time(profile);

	analyze = false;
	playback = true;
	std::vector<int16_t> reference;
	const std::array<unsigned, 5> rates = {150, 200, 250, 300, 400};
	std::array<std::vector<uint8_t>, rates.size()> expected;
	start(rom, root, "100");
	restore();
	for(int i = 0; i < 30; i++) step();
	capture = true;
	for(int i = 0; i < 320; i++) step();
	reference = pcm;
	capture = false;
	unsigned frame = 320;
	for(unsigned i = 0; i < rates.size(); i++) {
		while(frame < 320 * rates[i] / 100) { step(); ++frame; }
		expected[i] = save();
	}
	retro_unload_game();

	for(unsigned i = 0; i < rates.size(); i++) {
		auto rate = std::to_string(rates[i]);
		remap = rates[i] == 200;
		start(rom, root, rate.c_str());
		restore();
		for(int j = 0; j < 30; j++) step();
		retro_system_av_info av = {};
		retro_get_system_av_info(&av);
		capture = true;
		for(int j = 0; j < 320; j++) step(j < 3 ? (remap ? Button : Toggle) : 0);
		if(!active || fallback || pcm.size() != 2 * size_t(320 * 44100.0 / av.timing.fps))
			throw std::runtime_error("Playback interruption or sample count mismatch");
		double left = similarity(reference, pcm);
		double right = similarity(reference, pcm, true);
		bool equal = save() == expected[i];
		std::printf("%u %zu %.6f %.6f %d\n", rates[i], pcm.size()/2, left, right, equal);
		std::fflush(stdout);
		if(!equal) throw std::runtime_error("Game state diverged");
		if(!(left >= 0.98 && right >= 0.98)) throw std::runtime_error("Unexpected music timing");
		retro_unload_game();
	}

	remap = false;
	start(rom, root, "400");
	restore();
	capture = true;
	for(int i = 0; i < 600; i++) {
		if(i == 450) pcm.clear();
		step((i == 0 || i == 160 || i == 200 ? Toggle : 0) | (i % 45 < 2 ? Advance : 0));
	}
	if(!active || fallback || silent()) throw std::runtime_error("Missing playback after input");
	restore();
	pcm.clear();
	for(int i = 0; i < 150; i++) step();
	if(fallback || silent()) throw std::runtime_error("Missing playback after reload");
	retro_unload_game();
	if(fs::last_write_time(profile) != modified) throw std::runtime_error("Read-only profile changed");
	retro_deinit();
	std::puts("PASS clocks, state, stereo, profile, input and reload");
}
