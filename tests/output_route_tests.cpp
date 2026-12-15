// SPDX-License-Identifier: Apache-2.0
// Standalone offline output-converter regression: never links device code or opens hardware.
#include "core/OutputResampler.hpp"
#include "core/OutputRouteState.hpp"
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
static void routeReadback() {
    using namespace mspatial::core;
    ms_output_route_info route{};
    ms_output_device_info device{};
    device.sample_rate = 48000;
    routeLost(route);
    assert(!route.events && !route.available);
    routeReady(route, device, true);
    assert(route.available && route.generation == 1 && route.events == MS_OUTPUT_EVENT_ROUTE_CHANGED);
    routeReady(route, device, false);
    assert(!route.events && route.generation == 1);
    route.converting = 1;
    route.converter_latency_frames = 128;
    route.total_latency_seconds = .01;
    routeLost(route);
    assert(route.events == MS_OUTPUT_EVENT_DEVICE_LOST && !route.available && !route.converting);
    assert(!route.converter_latency_frames && route.total_latency_seconds == 0);
    routeLost(route);
    assert(!route.events && route.generation == 1);
    device.sample_rate = 16000;
    device.degraded_bluetooth = 1;
    routeReady(route, device, true);
    assert(route.generation == 2 && route.events == (MS_OUTPUT_EVENT_RECOVERED | MS_OUTPUT_EVENT_ROUTE_CHANGED |
           MS_OUTPUT_EVENT_RATE_CHANGED | MS_OUTPUT_EVENT_BLUETOOTH_DEGRADED));
    device.degraded_bluetooth = 0;
    device.sample_rate = 48000;
    routeReady(route, device, true);
    assert(route.events == (MS_OUTPUT_EVENT_ROUTE_CHANGED | MS_OUTPUT_EVENT_RATE_CHANGED | MS_OUTPUT_EVENT_BLUETOOTH_RESTORED));
}
int main() {
    routeReadback();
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
