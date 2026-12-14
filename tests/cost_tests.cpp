// Render cost per block at a busy game's load: 64 looping sources, 48 of them through HRTFs and the rest through the third-order
// ambisonic mix, each with 12 early reflections, a 256-tap measured set, the limiter. One render thread, as a host runs it. Prints
// mean, 95th and 99th percentile and worst cost per 256-frame block (5.33 ms at 48 kHz) and checks a generous bound, so a large
// regression fails while scheduling noise does not. Renders into memory; no device opens. The bound is for Apple M3 and later; the
// numbers printed are for the machine that ran it, and only a quiet machine gives representative ones.
#include "marathon_spatial/marathon_spatial.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    constexpr float rate = 48000.0f;
    constexpr std::uint32_t block = 256, sources = 64, hrtfVoices = 48, taps = 12, measured = 3000;
    ms_engine_desc desc;
    ms_engine_desc_default(&desc);
    desc.sample_rate = rate;
    desc.block_frames = block;
    desc.max_sources = 128;
    desc.max_hrtf_voices = hrtfVoices;
    desc.ambisonic_order = 3;
    desc.limiter = 1;
    ms_engine* engine = nullptr;
    check(ms_engine_create(&desc, &engine) == MS_OK, "the engine");
    ms_hrtf* hrtf = nullptr;
    const char* dir = std::getenv("MS_TEST_HRTF_DIR") ? std::getenv("MS_TEST_HRTF_DIR") : MS_DATA_DIR;
    const bool measuredSet = ms_hrtf_load((std::string(dir) + "/sadie2_d2_kemar.mshrtf").c_str(), rate, &hrtf) == MS_OK;
    if (!measuredSet) (void)ms_hrtf_create_sphere(0.0875f, rate, &hrtf);
    (void)ms_engine_set_hrtf(engine, hrtf);
    ms_hrtf_release(hrtf);
    std::mt19937 rng(5);
    std::normal_distribution<float> g(0.0f, 0.1f);
    std::vector<float> noise(std::size_t(rate) * 2);
    for (float& v : noise) v = g(rng);
    ms_buffer buffer = 0;
    check(ms_buffer_create(engine, noise.data(), noise.size(), 1, rate, &buffer) == MS_OK, "a noise buffer");
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    for (std::uint32_t s = 0; s < sources; ++s) {
        ms_source source = 0;
        if (ms_source_create(engine, &source) != MS_OK) continue;
        (void)ms_source_set_buffer(engine, source, buffer, 0, 1);
        const float azimuth = 6.2831853f * float(s) / sources, distance = 1.5f + 18.0f * float(s % 8) / 8.0f;
        (void)ms_source_set_pose(engine, source, {distance * std::sin(azimuth), u(rng), -distance * std::cos(azimuth)}, {0, 0, 0});
        ms_reflection_tap reflections[taps];
        for (std::uint32_t t = 0; t < taps; ++t) {
            ms_vec3 d{u(rng), u(rng), u(rng)};
            const float n = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) + 1e-6f;
            reflections[t] = {0.003f + 0.004f * float(t), {d.x / n, d.y / n, d.z / n}, {0.3f, 0.25f, 0.15f}};
        }
        (void)ms_source_set_reflections(engine, source, reflections, taps);
        (void)ms_source_play(engine, source, 0);
    }
    (void)ms_engine_commit(engine);
    std::vector<float> left(block), right(block);
    for (int i = 0; i < 100; ++i) (void)ms_engine_render(engine, left.data(), right.data(), block);
    std::vector<double> ms(measured);
    // The listener turns slowly throughout, so directions keep changing as they do in play.
    for (std::uint32_t i = 0; i < measured; ++i) {
        if (i % 16 == 0) {
            const float a = 0.002f * float(i);
            (void)ms_listener_set_pose(engine, {0, 1.6f, 0}, {0, 0, 0}, {std::sin(a), 0, -std::cos(a)}, {0, 1, 0});
            (void)ms_engine_commit(engine);
        }
        const auto begin = std::chrono::steady_clock::now();
        (void)ms_engine_render(engine, left.data(), right.data(), block);
        ms[i] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    }
    std::vector<double> sorted = ms;
    std::sort(sorted.begin(), sorted.end());
    double mean = 0;
    for (double v : ms) mean += v / measured;
    const double period = 1000.0 * block / rate, median = sorted[measured / 2], p95 = sorted[measured * 95 / 100], p99 = sorted[measured * 99 / 100],
                 worst = sorted.back();
    std::printf("  %u sources (%u HRTF, rest ambisonic, order 3), %u reflections each, %s set, %u-frame blocks (%.2f ms):\n", sources, hrtfVoices, taps,
                measuredSet ? "a measured 256-tap" : "the sphere", block, period);
    std::printf("  per block: median %.3f ms (%.1f %%), mean %.3f ms, p95 %.3f ms, p99 %.3f ms, worst %.3f ms; %.2f us per source\n", median,
                100 * median / period, mean, p95, p99, worst, 1000.0 * median / sources);
    // The median, because the tail moves with whatever else the machine is doing: a regression guard, not the budget.
    check(median < 0.5 * period, "median render cost under half a block (generous)");
    ms_engine_destroy(engine);
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
