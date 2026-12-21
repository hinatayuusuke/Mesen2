#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <vector>

// Compare the spectrum in consecutive 1/15-second windows. Direct sample
// equality would reject harmless changes in oscillator phase and DMA timing.
static double similarity(const std::vector<int16_t>& normal, const std::vector<int16_t>& fast, bool rightChannel = false, unsigned minWindows = 60)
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
					double next = samples[i + 2 * j + rightChannel] + coeff * p - q;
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
	if(!count || count < minWindows) throw std::runtime_error("Too little music for comparison");
	return sum / count;
}
