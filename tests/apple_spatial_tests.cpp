// Apple's spatial mixer as the final stage, offline: a bed renders to two ears, each channel from its own side. No device opens.
#include "marathon_spatial/marathon_spatial_apple.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    ms_speaker_layout bed{};
    check(ms_speaker_layout_preset(MS_SPEAKERS_7_1_4, &bed) == MS_OK && bed.count == 12, "a 7.1.4 bed");
    ms_apple_spatial* stage = nullptr;
    const ms_status made = ms_apple_spatial_create(48000.0f, &bed, 512, 0, &stage);
    if (made == MS_ERR_UNSUPPORTED) {
        std::printf("no spatial mixer on this system: skipped\n");
        return 77;
    }
    check(made == MS_OK && stage, "the stage is made");
    // Noise in one channel at a time, ears compared.
    const auto ears = [&](std::uint32_t channel) {
        std::vector<std::vector<float>> data(bed.count, std::vector<float>(512, 0.0f));
        std::vector<const float*> pointers(bed.count);
        for (std::uint32_t c = 0; c < bed.count; ++c) pointers[c] = data[c].data();
        std::mt19937 rng(channel + 1);
        std::normal_distribution<float> noise(0.0f, 0.1f);
        std::vector<float> l(512), r(512);
        double el = 0, er = 0;
        for (int block = 0; block < 60; ++block) {
            for (float& v : data[channel]) v = noise(rng);
            if (ms_apple_spatial_process(stage, pointers.data(), 512, l.data(), r.data()) != MS_OK) return std::pair{-1.0, -1.0};
            if (block < 10) continue;
            for (int n = 0; n < 512; ++n) { el += double(l[n]) * l[n]; er += double(r[n]) * r[n]; }
        }
        return std::pair{el, er};
    };
    // Our layouts turn left for a positive azimuth: 7.1.4's channel 0 is front left (+30), 1 front right, 4 side left (+90).
    const auto [fl, fr] = ears(0);
    const auto [rl, rr] = ears(1);
    const auto [sl, sr] = ears(4);
    std::printf("  front left: L %.3g R %.3g; front right: L %.3g R %.3g; side left: L %.3g R %.3g\n", fl, fr, rl, rr, sl, sr);
    check(fl > 0 && fr > 0, "the bed reaches both ears");
    check(fl > 1.3 * fr && rr > 1.3 * rl, "a front-left channel is louder at the left ear, front-right at the right");
    check(sl > 2 * sr, "a side channel is louder still at its own ear");
    std::vector<float> l(1024), r(1024);
    std::vector<const float*> none(bed.count, nullptr);
    check(ms_apple_spatial_process(stage, none.data(), 1024, l.data(), r.data()) == MS_ERR_LIMIT_REACHED, "more than max_frames is refused");
    std::printf("  personalised HRTF in use: %d (needs the entitlement and a profile)\n", ms_apple_spatial_personalized(stage));
    // One spatialiser, read back from the mixer: headphones through the output-type algorithm, an ambience bed, no reverb of its own,
    // head tracking as asked, personalised HRTF automatic, its own head rotation at zero.
    ms_apple_spatial_state state{};
    check(ms_apple_spatial_get_state(stage, &state) == MS_OK, "the mixer's state reads back");
    std::printf("  headphones %u, output-type algorithm %u, ambience bed %u, own reverb %u, head tracking %u, personalised mode %u, head rotation zero %u\n",
                state.headphones, state.use_output_type, state.ambience_bed, state.internal_reverb, state.head_tracking, state.personalized_mode,
                state.head_rotation_zero);
    check(state.headphones && state.use_output_type && state.ambience_bed, "headphone output, output-type algorithm, the bed as an ambience bed");
    check(!state.internal_reverb, "no reverb of the mixer's own: the engine has rendered the room");
    check(!state.head_tracking && state.head_rotation_zero, "head tracking off as asked, and no head rotation of its own");
    check(state.personalized_mode == 2, "personalised HRTF automatic");
    std::printf("  the mixer's own latency: %.2f ms\n", 1000.0 * state.latency_seconds);
    check(state.latency_seconds >= 0 && state.latency_seconds < 0.1f, "its own latency reads back within 0 to 100 ms");
    ms_apple_spatial_destroy(stage);
    ms_apple_spatial* tracked = nullptr;
    check(ms_apple_spatial_create(48000.0f, &bed, 512, 1, &tracked) == MS_OK && ms_apple_spatial_get_state(tracked, &state) == MS_OK &&
              state.head_tracking && state.head_rotation_zero,
          "asked for head tracking, the mixer reports it on (it follows AirPods only with the head-pose entitlement)");
    ms_apple_spatial_destroy(tracked);
    check(ms_apple_spatial_get_state(nullptr, &state) == MS_ERR_INVALID_ARGUMENT, "a null stage is refused");
    check(ms_apple_spatial_create(48000.0f, nullptr, 512, 0, &stage) == MS_ERR_INVALID_ARGUMENT, "a null bed is refused");
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
