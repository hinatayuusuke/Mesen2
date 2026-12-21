// Self-contained HuCard driver test. Usage: pce_psg_commands fresh-directory
#include "audio_test_host.h"
#include <fstream>

// The game posts the VBlank counter in zero page. The sound update in
// bank 1 uses it to select a fade, a new pitch and a short right-channel
// effect. The player must receive commands even on skipped sound ticks.
static void makeCard(const fs::path& path)
{
	std::vector<uint8_t> rom(16384, 0xea);
	unsigned pos = 0;
	auto emit = [&](std::initializer_list<uint8_t> code) {
		for(auto byte : code) rom.at(pos++) = byte;
	};
	emit({0x78,0xd4,0xa9,0xff,0x53,1,0xa9,0xf8,0x53,2,0xa2,0xff,0x9a,0x64,0,0x64,1});
	emit({0x03,5,0x13,8,0x23,0}); // enable VBlank status
	emit({0xa9,0xff,0x8d,1,8}); // master gain
	for(uint8_t ch : {0,1}) {
		emit({0xa9,ch,0x8d,0,8,0x9c,4,8});
		for(unsigned i = 0; i < 32; ++i) emit({0xa9,uint8_t(i < 16 ? 31 : 0),0x8d,6,8});
		emit({0xa9,uint8_t(ch ? 0x0f : 0xf0),0x8d,5,8,0xa9,250,0x8d,2,8,0x9c,3,8});
	}
	unsigned loop = pos;
	emit({0xad,0,0,0x29,0x20,0xf0,0xf9,0xe6,0,0x20,0x00,0xe4,0x4c,uint8_t(loop),uint8_t(0xe0+(loop>>8))});
	rom[0x1ffe] = 0;
	rom[0x1fff] = 0xe0;

	// Bank switching must be local to each copy of the CPU.
	pos = 0x400;
	emit({0x43,4,0x48,0xa9,1,0x53,4,0xa6,0,0x9c,0,8});
	emit({0xbd,0,0x40,0x8d,4,8,0xbd,0,0x41});
	// A note change after 100 *music* ticks is independent of the game.
	emit({0xe6,1,0xa4,1,0xc0,100,0x90,2,0xa9,200,0x8d,2,8});
	emit({0xa9,1,0x8d,0,8,0xbd,0,0x42,0x8d,4,8,0x68,0x53,4,0x60});
	for(unsigned i = 0; i < 256; ++i) {
		rom[0x2000+i] = i < 96 || i >= 148 ? 0x9f : i < 128 ? 0x9f-(i-96) : 0;
		rom[0x2100+i] = i < 148 ? 250 : 125;
		rom[0x2200+i] = i >= 160 && i < 192 ? 0x9f : 0;
	}
	std::ofstream(path, std::ios::binary).write((const char*)rom.data(), rom.size());
}

int main(int argc, char** argv)
{
	if(argc != 2) return 2;
	auto root = fs::absolute(argv[1]);
	initHost(root);
	auto card = root / "commands.pce";
	makeCard(card);
	start(card, root, "400");
	for(int i = 0; i < 64; i++) retro_run();
	capture = true;
	for(int i = 0; i < 44; i++) {
		pad = i == 0 ? 1u << RETRO_DEVICE_ID_JOYPAD_R3 : 0;
		pcm.clear();
		retro_run();
		int left = 0, right = 0, crossings = 0;
		for(size_t j = 0; j+1 < pcm.size(); j += 2) {
			left = std::max(left, std::abs(int(pcm[j])));
			right = std::max(right, std::abs(int(pcm[j+1])));
			if(j && pcm[j-2] < 0 && pcm[j] >= 0) crossings++;
		}
		if(pcm.empty()) throw std::runtime_error("No audio output");
		if(i >= 2 && i <= 7 && (left < 3000 || crossings < 7 || crossings > 8))
			throw std::runtime_error("Initial note missing or out of tune");
		if(i == 12 && (left < 200 || left > 1200)) throw std::runtime_error("Fade timing");
		if(i >= 18 && i <= 19 && left > 10) throw std::runtime_error("Fade did not reach silence");
		if(i >= 23 && i <= 34 && (crossings < 14 || crossings > 16))
			throw std::runtime_error("Song change did not follow game clock");
		if((i >= 26 && i <= 30 && right < 3000) || ((i < 23 || i > 35) && right > 100))
			throw std::runtime_error("Effect timing");
		if(i >= 37 && (crossings < 9 || crossings > 10))
			throw std::runtime_error("Note change did not follow music clock");
	}
	retro_unload_game();
	retro_deinit();
	if(!active || fallback) throw std::runtime_error("Playback failed");
	std::puts("PASS fade, song change, effect, independent music clock and banking");
}
