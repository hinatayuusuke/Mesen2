// Optional Linux regression for the Japanese Goemon Gaiden 2 ROM (VRC4c).
// Pass a local ROM path and a new directory. No game data is included.
#include "audio_test_host.h"
#include <cmath>

static constexpr unsigned A = 1u << RETRO_DEVICE_ID_JOYPAD_A;
static constexpr unsigned Start = 1u << RETRO_DEVICE_ID_JOYPAD_START;
static constexpr unsigned Toggle = 1u << RETRO_DEVICE_ID_JOYPAD_R3;
static constexpr unsigned Right = 1u << RETRO_DEVICE_ID_JOYPAD_RIGHT;

static void checkAudio()
{
	if(!active || fallback || std::none_of(pcm.begin(), pcm.end(), [](int16_t v) { return v != 0; })) {
		throw std::runtime_error("Missing or interrupted normal-speed audio");
	}
}

// Compare the spectrum in consecutive 1/15-second windows. Direct sample
// equality would reject harmless changes in oscillator phase and DMA timing.
static double similarity(const std::vector<int16_t>& normal, const std::vector<int16_t>& fast)
{
	constexpr size_t window = 2940;
	double sum = 0;
	unsigned count = 0;
	for(size_t i = 0; i + window * 2 <= std::min(normal.size(), fast.size()); i += window * 2) {
		double dot = 0, aa = 0, bb = 0;
		for(int bin = 4; bin < 200; ++bin) {
			const double coeff = 2 * std::cos(6.283185307179586 * bin / window);
			auto magnitude = [&](const std::vector<int16_t>& samples) {
				double p = 0, q = 0;
				for(size_t j = 0; j < window; ++j) {
					double next = samples[i + 2 * j] + coeff * p - q;
					q = p;
					p = next;
				}
				return std::sqrt(std::max(0.0, p*p + q*q - coeff*p*q));
			};
			double a = magnitude(normal), b = magnitude(fast);
			dot += a*b;
			aa += a*a;
			bb += b*b;
		}
		if(aa || bb) {
			sum += aa && bb ? dot / std::sqrt(aa * bb) : 0;
			++count;
		}
	}
	if(count < 60) throw std::runtime_error("Too little music for comparison");
	return sum / count;
}

int main(int argc, char** argv)
{
	if(argc != 3) return 2;
	const auto rom = fs::absolute(argv[1]).string();
	const auto root = fs::absolute(argv[2]);
	const auto profile = fs::path("TurboAudio") / "2C384B4C2CE4E90425238BE3F8477DBCBD2EA4B0.zip";
	initHost(root);
	start(rom, root, "200");
	for(int i = 0; i < 2300; ++i) retro_run();
	retro_unload_game();
	if(!fs::exists(root / profile)) throw std::runtime_error("Missing VRC4 profile");

	std::vector<int16_t> normal;
	for(auto rate : {"100", "150", "200", "250", "300", "400"}) {
		const bool turbo = std::stoi(rate) > 100;
		std::vector<int16_t> idle;
		for(bool move : {false, true}) {
			if(!turbo && move) continue;
			const auto dir = root / (std::string(rate) + (move ? "-move" : "-idle"));
			fs::create_directories(dir / profile.parent_path());
			fs::copy_file(root / profile, dir / profile);
			start(rom, dir, rate);
			for(int i = 0; i < (move ? 335 : 560); ++i) {
				pad = i >= 90 && i < 93 ? Start : i >= 120 && i < 123 ? A : 0;
				if(i == 150 && turbo) pad = Toggle;
				if(move && i >= 245 && i < 248) pad = Right;
				capture = i >= 180;
				retro_run();
			}
			if(turbo) checkAudio();
			if(!turbo) normal = pcm;
			else if(!move) {
				double score = similarity(normal, pcm);
				std::printf("%s%% music similarity %.3f\n", rate, score);
				if(score < 0.90) throw std::runtime_error("Music timing differs");
				idle = pcm;
			} else if(pcm.size() > idle.size() || std::equal(pcm.begin(), pcm.end(), idle.begin())) {
				throw std::runtime_error("Missing cursor sound");
			}
			retro_unload_game();
		}
	}
	// Cross name confirmation and the delayed music request in the opening.
	start(rom, root, "200");
	for(int i = 0; i < 2650; ++i) {
		pad = i >= 90 && i % 30 < 3 ? (i % 60 < 3 ? A : Start) : 0;
		if(i == 150) pad = Toggle;
		capture = i >= 150;
		retro_run();
	}
	checkAudio();
	retro_unload_game();
	retro_deinit();
	std::puts("PASS VRC4 music, cursor and opening");
}
