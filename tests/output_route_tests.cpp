// SPDX-License-Identifier: Apache-2.0
// Standalone offline output-converter regression: never links device code or opens hardware.
#include "core/OutputResampler.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>
static std::vector<float> tone(double input, double output, double frequency, unsigned chunk) {
    mspatial::core::OutputResampler converter;
    converter.configure(input, output, 2);
    std::vector<float> result(12000), other(12000), scratch(512);
    float* work[] = {scratch.data(), scratch.data() + 256};
    std::uint64_t cursor = 0;
    for (unsigned offset = 0; offset < result.size();) {
        const unsigned count = std::min(chunk, unsigned(result.size() - offset));
        float* destination[] = {result.data() + offset, other.data() + offset};
        converter.process(destination, count, work, [&](unsigned frames) {
            for (unsigned i = 0; i < frames; ++i) {
                work[0][i] = float(std::sin(6.283185307179586 * frequency * cursor++ / input));
                work[1][i] = 0;
            }
        });
        offset += count;
    }
    for (float sample : other) assert(sample == 0);
    return result;
}
static double rms(const std::vector<float>& samples) {
    double power = 0;
    for (unsigned i = 1000; i < samples.size(); ++i) power += samples[i] * samples[i];
    return std::sqrt(power / (samples.size() - 1000));
}
int main() {
    for (auto rates : {std::pair<double,double>{48000,44100}, {44100,48000}, {48000,16000}, {96000,48000}}) {
        const auto a = tone(rates.first, rates.second, 1000, 1);
        const auto b = tone(rates.first, rates.second, 1000, 511);
        assert(a == b);
        assert(std::abs(rms(a) - std::sqrt(.5)) < .003);
    }
    const double rejection = rms(tone(48000, 16000, 12000, 127));
    assert(rejection < .0001);
    assert(rms(tone(48000, 44100, 23500, 128)) < .001);
    std::printf("Output SRC: chunk invariant, isolated channels, unity passband, alias rejection %.2f dB\n", 20 * std::log10(rejection / std::sqrt(.5)));
}
