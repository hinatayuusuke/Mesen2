// Self-contained libretro regression. Pass a new test directory as argv[1].
#include "audio_test_host.h"
#include <fstream>
#include <thread>
#include <chrono>

static bool analyze = false, playback = false, dirty = false;

static bool options(unsigned cmd, void* data)
{
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE) {
		*static_cast<bool*>(data) = dirty;
		dirty = false;
		return true;
	}
	if(cmd == RETRO_ENVIRONMENT_GET_VARIABLE) {
		auto* v = static_cast<retro_variable*>(data);
		if(!std::strcmp(v->key, "mesen2_turbo_auto_analysis")) {
			v->value = analyze ? "enabled" : "disabled";
			return true;
		}
		if(!std::strcmp(v->key, "mesen2_turbo_normal_speed_audio")) {
			v->value = playback ? "enabled" : "disabled";
			return true;
		}
	}
	return environment(cmd, data);
}

static void makeToneRom(const fs::path& path, unsigned voice)
{
	// NROM with a pulse sweeping between approximately 250 and 290 Hz.
	// The NMI calls a recurring sound routine that the analyzer can identify.
	std::vector<uint8_t> rom(16 + 32768 + 8192);
	const uint8_t header[] = {'N','E','S',0x1a,2,1};
	const uint8_t init[] = {
		0x78,0xd8,0xa2,0xff,0x9a,0xa9,1,0x8d,0x15,0x40,0xa9,0x7f,0x8d,1,0x40,
		0xa9,0xbf,0x8d,0,0x40,0xa9,1,0x8d,3,0x40,
		0xa9,0x80,0x8d,0,0x20,0x4c,0x1e,0xe0
	};
	const uint8_t nmi[] = {0x20,0,0xe1,0x40};
	// The optional VRC6b cases leave the built-in APU silent. A0/A1
	// are swapped, so the frequency low byte is at raw register +2.
	const uint8_t target = voice ? uint8_t(0x80 + voice * 0x10) : 0x40;
	const uint8_t low = voice == 3 ? 0xC0 : 0x80;
	const uint8_t update[] = {0xe6,0x20,0xa5,0x20,0x29,0x3f,0x09,low,0x8d,2,target,0x60};
	const uint8_t vectors[] = {0x80,0xe0,0,0xe0,0x83,0xe0};
	std::copy(std::begin(header), std::end(header), rom.begin());
	if(voice) {
		rom[6] = 0xA0;
		rom[7] = 0x18; // NES 2.0, mapper 26
		const uint8_t level = voice == 3 ? 32 : 0x7F;
		const uint8_t vrcInit[] = {
			0x78,0xd8,0xa2,0xff,0x9a,0xa9,level,0x8d,0,target,0xa9,0x81,0x8d,1,target,
			0xa9,0x80,0x8d,0,0x20,0x4c,0x14,0xe0
		};
		std::copy(std::begin(vrcInit), std::end(vrcInit), rom.begin() + 16 + 0x6000);
	} else {
		std::copy(std::begin(init), std::end(init), rom.begin() + 16 + 0x6000);
	}
	std::copy(std::begin(nmi), std::end(nmi), rom.begin() + 16 + 0x6080);
	std::copy(std::begin(update), std::end(update), rom.begin() + 16 + 0x6100);
	std::copy(std::begin(vectors), std::end(vectors), rom.begin() + 16 + 0x7ffa);
	std::ofstream(path, std::ios::binary).write(reinterpret_cast<char*>(rom.data()), rom.size());
}

static void run(unsigned count)
{
	while(count--) retro_run();
}

static void checkTone(bool expectedNormal)
{
	capture = false;
	run(8);
	pcm.clear();
	capture = true;
	run(60);
	capture = false;
	if(pcm.size() < 87000 || pcm.size() > 89000) throw std::runtime_error("Unexpected audio length");
	unsigned rises = 0;
	bool low = false;
	for(size_t i = 0; i < pcm.size(); i += 2) {
		if(pcm[i] < -100) low = true;
		if(low && pcm[i] > 100) {
			++rises;
			low = false;
		}
	}
	std::printf("Analysis %d, playback %d, pulse count %u\n", analyze, playback, rises);
	if(expectedNormal ? (rises < 240 || rises > 300) : (rises < 480 || rises > 600)) {
		throw std::runtime_error("Unexpected pitch");
	}
}

int main(int argc, char** argv)
{
	if(argc != 2 && argc != 3) return 2;
	unsigned voice = argc == 3 ? std::stoul(argv[2]) : 0;
	if(voice > 3) return 2;
	const auto root = fs::absolute(argv[1]);
	initHost(root);
	retro_set_environment(options);
	const auto file = root / "tone.nes";
	makeToneRom(file, voice);
	auto archive = [&]() -> fs::path {
		if(fs::exists(root / "TurboAudio")) {
			for(auto& item : fs::directory_iterator(root / "TurboAudio")) {
				if(item.path().extension() == ".zip") return item.path();
			}
		}
		return {};
	};
	auto beginTurbo = [&]() {
		start(file.string(), root, "200");
		run(25);
		pad = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
		run(1);
		pad = 0;
	};

	beginTurbo();
	run(600);
	checkTone(false);
	if(!archive().empty()) throw std::runtime_error("Analysis was disabled");
	analyze = dirty = true;
	for(int i = 0; i < 300 && archive().empty(); i++) {
		run(10);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	const auto zip = archive();
	if(zip.empty()) throw std::runtime_error("Analysis-only mode did not save a profile");
	checkTone(false);
	if(active) throw std::runtime_error("Analysis enabled playback");
	playback = dirty = true;
	checkTone(true);
	analyze = false;
	dirty = true;
	checkTone(true);
	auto timestamp = fs::last_write_time(zip);
	playback = false;
	dirty = true;
	checkTone(false);
	retro_unload_game();

	playback = true;
	beginTurbo();
	checkTone(true);
	run(600);
	if(!active || fallback || fs::last_write_time(zip) != timestamp) throw std::runtime_error("Read-only playback failed");
	retro_unload_game();
	retro_deinit();
	std::puts("PASS independent analysis, live playback changes and saved profile reuse");
}
