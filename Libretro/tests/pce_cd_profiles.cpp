// Usage: pce_cd_profiles Tokimeki.cue syscard3.pce fresh-directory
#include "audio_test_host.h"
#include "audio_similarity.h"
#include "Utilities/miniz.h"
#include <fstream>

static bool analyze = true, playback = false, changed = false;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;

static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE) {
		*static_cast<bool*>(data) = changed;
		changed = false;
		return true;
	}
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto v = static_cast<retro_variable*>(data);
		if(!strcmp(v->key, "mesen2_turbo_auto_analysis")) v->value = analyze ? "enabled" : "disabled";
		else if(!strcmp(v->key, "mesen2_turbo_normal_speed_audio")) v->value = playback ? "enabled" : "disabled";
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

using State = std::vector<uint8_t>;

static State save()
{
	State state(retro_serialize_size());
	if(!retro_serialize(state.data(), state.size())) throw std::runtime_error("save");
	return state;
}

static void restore(const State& state)
{
	if(!retro_unserialize(state.data(), state.size())) throw std::runtime_error("restore");
}

// Simulate an overlay replacement at the very same entry point. Change
// one byte just before the driver in a disposable, in-memory save only.
static State variant(const State& input)
{
	uint32_t size, packed;
	std::memcpy(&size, input.data() + 1, 4);
	std::memcpy(&packed, input.data() + 5, 4);
	if(input[0] != 1 || packed > input.size() - 9 || size > 10000000) throw std::runtime_error("state format");
	State raw(1 + size);
	mz_ulong n = size;
	if(mz_uncompress(raw.data() + 1, &n, input.data() + 9, packed) != MZ_OK || n != size)
		throw std::runtime_error("state compression");
	const char key[] = "memoryManager.cardRam";
	auto start = std::search(raw.begin(), raw.end(), std::begin(key), std::end(key));
	size_t offset = (start - raw.begin()) + sizeof(key) + 4 + (0x73 - 0x68) * 0x2000 + 0x2D0;
	if(raw.at(offset + 14) != 0x48) throw std::runtime_error("wrong overlay");
	raw.at(offset) ^= 1;
	return raw;
}

static std::string readFile(const fs::path& path)
{
	std::ifstream file(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(file), {});
}

int main(int argc, char** argv)
{
	if(argc != 4) return 2;
	auto root = fs::absolute(argv[3]);
	auto rom = fs::absolute(argv[1]).string();
	initHost(root);
	retro_set_environment(options);
	fs::copy_file(argv[2], root / "syscard3.pce");
	start(rom, root, "400");
	for(unsigned i = 0; i < 2450; ++i) {
		unsigned buttons = i >= 100 && i < 106 ? 1u << RETRO_DEVICE_ID_JOYPAD_START : 0;
		if(i >= 650 && i < 1700 && (i - 650) % 120 < 4) buttons = 1u << RETRO_DEVICE_ID_JOYPAD_START;
		if(i >= 1720 && i < 2370 && (i - 1720) % 105 < 4) buttons = 1u << RETRO_DEVICE_ID_JOYPAD_A;
		step(buttons);
	}
	auto original = save(), other = variant(original);
	retro_unload_game();
	fs::path zip;
	for(auto& file : fs::directory_iterator(root / "TurboAudio")) {
		if(file.path().extension() != ".zip") continue;
		if(!zip.empty()) throw std::runtime_error("multiple archives");
		zip = file.path();
	}
	auto first = readFile(zip);
	if(first.empty()) throw std::runtime_error("analysis without playback did not save");
	auto modified = fs::last_write_time(zip);

	analyze = false;
	playback = true;
	start(rom, root, "400");
	constexpr unsigned warmup = 6, frames = 180;
	restore(original);
	for(unsigned i = 0; i < warmup; ++i) step();
	capture = true;
	for(unsigned i = 0; i < frames; ++i) step();
	auto normal = pcm;
	capture = false;
	for(unsigned i = frames; i < frames * 4; ++i) step();
	auto expected = save();
	retro_unload_game();

	auto compare = [&](const State& state, bool match) {
		start(rom, root, "400");
		restore(state);
		for(unsigned i = 0; i < warmup; ++i) step();
		capture = true;
		for(unsigned i = 0; i < frames; ++i) step(i == 0 ? Toggle : 0);
		capture = false;
		if(state == original && save() != expected) throw std::runtime_error("game state changed");
		double score = std::min(similarity(normal, pcm, false, 40), similarity(normal, pcm, true, 40));
		std::printf("expected %s, similarity %.6f\n", match ? "hit" : "miss", score);
		std::fflush(stdout);
		if(match ? score < 0.95 : score >= 0.90) throw std::runtime_error("incorrect profile selection");
		retro_unload_game();
	};
	compare(original, true);
	compare(other, false);
	playback = false;
	compare(original, false);
	if(readFile(zip) != first || fs::last_write_time(zip) != modified)
		throw std::runtime_error("read-only profile changed");

	start(rom, root, "400");
	restore(other);
	analyze = changed = true;
	playback = false;
	for(int i = 0; i < 100; ++i) step();
	retro_unload_game();
	auto both = readFile(zip);
	if(both == first || both.empty()) throw std::runtime_error("missing second profile");
	analyze = false;
	playback = true;
	compare(other, true);
	compare(original, true);
	if(readFile(zip) != both) throw std::runtime_error("unexpected rewrite");
	// Only the private test directory is used here. A damaged cache must
	// neither activate a driver nor be replaced by an automatic save.
	auto backup = root / "good.zip";
	fs::rename(zip, backup);
	auto broken = both.substr(0, both.size() / 2);
	std::ofstream(zip, std::ios::binary).write(broken.data(), broken.size());
	compare(original, false);
	analyze = true;
	start(rom, root, "400");
	restore(original);
	for(unsigned i = 0; i < 100; ++i) step();
	retro_unload_game();
	if(readFile(zip) != broken) throw std::runtime_error("overwrote a damaged archive");
	fs::remove(zip);
	fs::rename(backup, zip);
	retro_deinit();
	std::puts("PASS independent options, reload, code replacement, multiple profiles and damaged archive");
}
