// Optional Japanese MADARA regression. Run with a local ROM and a new directory.
#include "audio_test_host.h"
#include "audio_similarity.h"

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned B = 1u << RETRO_DEVICE_ID_JOYPAD_B;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static constexpr unsigned Right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;
static constexpr unsigned Left = 1u << RETRO_DEVICE_ID_JOYPAD_LEFT;
static constexpr unsigned Down = 1u << RETRO_DEVICE_ID_JOYPAD_DOWN;
static constexpr unsigned Up = 1u << RETRO_DEVICE_ID_JOYPAD_UP;

static bool analyze = true;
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

struct Press { unsigned frame, button, duration; };

static void run(unsigned count, std::initializer_list<Press> inputs)
{
	for(unsigned i = 0; i < count; ++i) {
		pad = 0;
		for(auto key : inputs) {
			if(i >= key.frame && i < key.frame + key.duration) pad |= key.button;
		}
		retro_run();
	}
}

static std::vector<uint8_t> save()
{
	std::vector<uint8_t> state(retro_serialize_size());
	if(!retro_serialize(state.data(), state.size())) throw std::runtime_error("Save failed");
	return state;
}

static void restore(const std::vector<uint8_t>& state)
{
	if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("Restore failed");
	active = fallback = false;
	pcm.clear();
}

static void checkAudio()
{
	if(!active || fallback || std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; })) {
		throw std::runtime_error("Missing or interrupted normal-speed audio");
	}
}

int main(int argc, char** argv)
{
	if(argc != 3) return 2;
	const auto rom = fs::absolute(argv[1]).string();
	const auto root = fs::absolute(argv[2]);
	initHost(root);
	retro_set_environment(options);
	start(rom, root, "200");
	// Start a new game, advance through the opening and leave the room.
	for(unsigned i = 0; i < 3700; ++i) {
		pad = i >= 90 && i % 30 < 3 ? (i % 60 < 3 ? A : Start) : 0;
		retro_run();
	}
	const auto profile = root / "TurboAudio" / "E6B6A78A78116223F14903158E813F0ED7CDBCF3.zip";
	if(!fs::exists(profile)) throw std::runtime_error("Missing VRC6b profile");
	std::puts("Opening profile saved");
	for(unsigned i = 0; i < 9500; ++i) {
		pad = i >= 20 && i % 20 < 4 ? (i % 40 < 4 ? A : Start) : 0;
		retro_run();
	}
	for(unsigned i = 0; i < 8; ++i) run(20, {{5,B,3}});
	run(940, {{20,Down,230}, {260,Down,660}});
	run(660, {{1,Right,44}, {60,Down,580}});
	run(840, {{1,Left,140}, {150,Down,410}});
	const auto field = save();
	run(2100, {{1,Right,700}, {720,Up,350}, {1075,Left,350}, {1440,Down,560}});
	const auto battle = save();
	std::puts("Field and battle states saved");
	retro_unload_game();

	analyze = false;
	const auto timestamp = fs::last_write_time(profile);
	std::vector<int16_t> normal;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		const bool turbo = std::stoi(rate) > 100;
		start(rom, root, rate);
		restore(battle);
		run(60, {});
		capture = true;
		run(600, {{0, turbo ? Toggle : 0, 3}});
		if(turbo) {
			checkAudio();
			double score = similarity(normal, pcm);
			std::printf("%s%% battle music similarity %.3f\n", rate, score);
			if(score < 0.90) throw std::runtime_error("Battle music timing differs");
		} else {
			normal = pcm;
		}
		retro_unload_game();
	}

	start(rom, root, "200");
	restore(field);
	capture = true;
	run(1300, {{1,Right,399}, {400,Toggle,2}, {560,Up,175}, {738,Left,175}, {920,Down,280}});
	checkAudio();
	retro_unload_game();
	start(rom, root, "200");
	restore(battle);
	capture = true;
	// Attack, wait through the victory theme, then dismiss the results.
	run(2165, {{10,A,4}, {107,A,4}, {210,B,4}, {400,B,4}, {430,Toggle,4}});
	checkAudio();
	pcm.clear();
	run(700, {{5,A,3}, {100,A,3}, {200,A,3}, {400,B,3}});
	checkAudio();
	run(100, {{0,Toggle,3}});
	active = fallback = false;
	run(160, {{0,Toggle,3}});
	checkAudio();
	retro_unload_game();
	if(timestamp != fs::last_write_time(profile)) throw std::runtime_error("Read-only profile modified");
	retro_deinit();
	std::puts("PASS VRC6b opening, profile reload, battle, victory and field return");
}
