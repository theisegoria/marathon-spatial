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

int main(int argc, char** argv) {
    std::string profile = "legacy";
    std::uint32_t block = 256, sources = 64, measured = 3000;
    bool movingTaps = false;  // Republish every tap before every block, its delay, gains and direction drifting, as a tracer might at worst.
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--profile" && i + 1 < argc) profile = argv[++i];
        else if (arg == "--moving-taps") movingTaps = true;
        else if ((arg == "--block" || arg == "--sources" || arg == "--iterations") && i + 1 < argc) {
            char* end = nullptr; const auto value = std::strtoul(argv[++i], &end, 10);
            if (!end || *end || value > 100000) return 2;
            if (arg == "--block") block = unsigned(value);
            else if (arg == "--sources") sources = unsigned(value);
            else measured = unsigned(value);
        } else return 2;
    }
    if ((block != 128 && block != 256) || sources < 1 || sources > 128 || measured < 100 || measured > 100000 ||
        (profile != "legacy" && profile != "direct" && profile != "overflow" && profile != "reflections" &&
         profile != "octave" && profile != "stereo" && profile != "dry")) return 2;
    const std::uint32_t hrtfVoices = profile == "direct" ? sources : profile == "overflow" ? std::min(8u, sources) : 48;
    const bool octave = profile == "octave";
    const std::uint32_t taps = profile == "legacy" || profile == "reflections" || octave ? 12 : 0;
    constexpr float rate = 48000.0f;

    ms_engine_desc desc;
    ms_engine_desc_default(&desc);
    desc.sample_rate = rate;
    desc.block_frames = block;
    desc.max_sources = 128;
    desc.max_hrtf_voices = hrtfVoices;
    desc.ambisonic_order = 3;
    desc.limiter = 1;
    if (profile == "stereo") ms_speaker_layout_preset(MS_SPEAKERS_STEREO, &desc.speakers);
    ms_engine* engine = nullptr;
    check(ms_engine_create(&desc, &engine) == MS_OK, "the engine");
    if (!engine) return 1;
    ms_hrtf* hrtf = nullptr;
    const char* dir = std::getenv("MS_TEST_HRTF_DIR") ? std::getenv("MS_TEST_HRTF_DIR") : MS_DATA_DIR;
    const bool measuredSet = ms_hrtf_load((std::string(dir) + "/sadie2_d2_kemar.mshrtf").c_str(), rate, &hrtf) == MS_OK;
    if (!measuredSet) (void)ms_hrtf_create_sphere(0.0875f, rate, &hrtf);
    check(hrtf && ms_engine_set_hrtf(engine, hrtf) == MS_OK, "the HRTF set");
    ms_hrtf_release(hrtf);
    std::mt19937 rng(5);
    std::normal_distribution<float> g(0.0f, 0.1f);
    std::vector<float> noise(std::size_t(rate) * 2);
    for (float& v : noise) v = g(rng);
    ms_buffer buffer = 0;
    check(ms_buffer_create(engine, noise.data(), noise.size(), 1, rate, &buffer) == MS_OK, "a noise buffer");
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    std::uint32_t configured = 0;
    // Octave taps reuse every three-band draw: the octave centres take the original low (<400 Hz), mid and high (>2500 Hz) gains.
    const auto publish = [&](ms_source source, const std::vector<ms_reflection_tap>& reflections) {
        if (!octave) return ms_source_set_reflections(engine, source, reflections.data(), std::uint32_t(reflections.size()));
        std::vector<ms_reflection_tap_octave> extended;
        for (const auto& tap : reflections) {
            const auto* g = tap.gain;
            extended.push_back({tap.delay_seconds, tap.direction, {g[0], g[0], g[0], g[1], g[1], g[1], g[2], g[2]}});
        }
        return ms_source_set_reflections_octave(engine, source, extended.data(), std::uint32_t(extended.size()));
    };
    std::vector<ms_source> created;
    std::vector<std::vector<ms_reflection_tap>> published;
    for (std::uint32_t s = 0; s < sources; ++s) {
        ms_source source = 0;
        if (ms_source_create(engine, &source) != MS_OK) continue;
        if (ms_source_set_buffer(engine, source, buffer, 0, 1) != MS_OK) continue;
        const float azimuth = 6.2831853f * float(s) / sources, distance = 1.5f + 18.0f * float(s % 8) / 8.0f;
        if (ms_source_set_pose(engine, source, {distance * std::sin(azimuth), u(rng), -distance * std::cos(azimuth)}, {0, 0, 0}) != MS_OK) continue;
        std::vector<ms_reflection_tap> reflections(taps);
        for (std::uint32_t t = 0; t < taps; ++t) {
            ms_vec3 d{u(rng), u(rng), u(rng)};
            const float n = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z) + 1e-6f;
            reflections[t] = {0.003f + 0.004f * float(t), {d.x / n, d.y / n, d.z / n}, {0.3f, 0.25f, 0.15f}};
        }
        if (publish(source, reflections) != MS_OK) continue;
        if (ms_source_play(engine, source, 0) == MS_OK) ++configured;
        created.push_back(source);
        published.push_back(reflections);
    }
    check(configured == sources && ms_engine_commit(engine) == MS_OK, "all requested sources and taps committed");
    if (failures) {
        ms_engine_destroy(engine);
        return 1;
    }
    std::vector<float> left(block), right(block);
    float* stereo[] = {left.data(), right.data()};
    auto render = [&] {
        if (profile == "stereo") return ms_engine_render_speakers(engine, stereo, block);
        return ms_engine_render(engine, left.data(), right.data(), block);
    };
    for (int i = 0; i < 100; ++i) (void)render();
    std::vector<double> ms(measured);
    // The listener turns slowly throughout, so directions keep changing as they do in play.
    for (std::uint32_t i = 0; i < measured; ++i) {
        if (i % 16 == 0) {
            const float a = 0.002f * float(i);
            (void)ms_listener_set_pose(engine, {0, 1.6f, 0}, {0, 0, 0}, {std::sin(a), 0, -std::cos(a)}, {0, 1, 0});
            (void)ms_engine_commit(engine);
        }
        if (movingTaps) {
            // Every path a little longer or shorter (up to 10 samples), a little louder or quieter, and turned a little.
            for (std::size_t s = 0; s < created.size(); ++s) {
                std::vector<ms_reflection_tap> moved = published[s];
                for (std::size_t t = 0; t < moved.size(); ++t) {
                    const float phase = 0.05f * float(i) + float(s) + 0.7f * float(t);
                    moved[t].delay_seconds += 2e-4f * std::sin(phase);
                    for (float& g : moved[t].gain) g *= 1.0f + 0.1f * std::sin(1.3f * phase);
                    moved[t].direction.x += 0.05f * std::sin(0.9f * phase);
                }
                (void)publish(created[s], moved);
            }
            (void)ms_engine_commit(engine);
        }
        const auto begin = std::chrono::steady_clock::now();
        const auto frame = render();
        ms[i] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
        if (frame != std::uint64_t(i + 101) * block) {
            std::fprintf(stderr, "render did not advance by a complete block\n");
            ms_engine_destroy(engine);
            return 1;
        }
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
    const auto deadlineMisses = std::count_if(ms.begin(), ms.end(), [period](double cost) { return cost > period; });
    std::printf("MS_BENCHMARK_JSON={\"profile\":\"%s\",\"moving_taps\":%s,\"sample_rate\":48000,\"block_frames\":%u,\"sources\":%u,\"hrtf_voice_limit\":%u,\"reflections_per_source\":%u,\"reflection_bands\":%u,\"reflection_sources\":%u,\"iterations\":%u,\"measured_hrtf\":%s,\"median_ms\":%.9f,\"mean_ms\":%.9f,\"p95_ms\":%.9f,\"p99_ms\":%.9f,\"worst_ms\":%.9f,\"period_ms\":%.9f,\"p99_period_fraction\":%.9f,\"deadline_misses\":%llu}\n",
        profile.c_str(), movingTaps ? "true" : "false", block, sources, hrtfVoices, taps, octave ? 8u : taps ? 3u : 0u,
        octave ? sources : taps ? std::min(sources, hrtfVoices) : 0u, measured, measuredSet ? "true" : "false", median, mean, p95, p99, worst, period, p99 / period, (unsigned long long)deadlineMisses);
    ms_engine_destroy(engine);
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
