// Octave reflections on direct and shared voices; offline, no output device.
#include "marathon_spatial/marathon_spatial.h"
#include "marathon_spatial/marathon_spatial_eval.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <vector>
namespace {
int failures = 0;
ms_hrtf *referenceHrtf = nullptr;
void check(bool ok, const char *text) {
    std::printf("%s %s\n", ok ? "ok" : "FAIL", text);
    if (!ok)
        ++failures;
}
struct Noise {
    unsigned seed = 1234567;
};
unsigned noise(void *user, float *output, unsigned n) {
    auto &s = *static_cast<Noise *>(user);
    for (unsigned i = 0; i < n; ++i) {
        s.seed = s.seed * 1664525u + 1013904223u;
        output[i] = (float(s.seed >> 8) / 8388608.f - 1.f) * .01f;
    }
    return n;
}
struct Gate {
    Noise noise;
    bool on = true;
};
unsigned gated(void *user, float *output, unsigned n) {
    auto &g = *static_cast<Gate *>(user);
    if (g.on) return noise(&g.noise, output, n);
    std::fill_n(output, n, 0.f);
    return n;
}
// Energy after an octave tap rests (no taps published) while its source falls silent, then returns.
double energyAfterRest() {
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    d.max_sources = 1;
    d.max_hrtf_voices = 0;
    d.ambisonic_order = 1;
    d.limiter = 0;
    ms_engine *engine = nullptr;
    if (ms_engine_create(&d, &engine) != MS_OK) return -1;
    ms_engine_set_hrtf(engine, referenceHrtf);
    ms_source source;
    ms_source_create(engine, &source);
    ms_source_params p;
    ms_source_params_default(&p);
    p.position = {0, 0, -2};
    p.mode = MS_SPATIAL_AMBISONIC;
    p.air_absorption = 0;
    p.doppler = 0;
    ms_source_set_params(engine, source, &p);
    Gate gate;
    ms_source_set_callback(engine, source, gated, &gate);
    ms_reflection_tap_octave tap{};
    tap.delay_seconds = .1f;
    tap.direction = {1, 0, 0};
    std::fill_n(tap.gain, 8, 1.f);
    ms_source_set_reflections_octave(engine, source, &tap, 1);
    ms_source_play(engine, source, 0);
    ms_engine_commit(engine);
    std::vector<float> l(24000), r(24000);
    ms_engine_render(engine, l.data(), r.data(), 24000);  // Half a second of noise, heard by the tap.
    gate.on = false;
    ms_source_set_reflections_octave(engine, source, nullptr, 0);
    ms_engine_commit(engine);
    ms_engine_render(engine, l.data(), r.data(), 14400);  // The tap fades and rests; the source is silent.
    ms_source_set_reflections_octave(engine, source, &tap, 1);
    ms_engine_commit(engine);
    ms_engine_render(engine, l.data(), r.data(), 9600);  // The tap returns.
    double e = 0;
    for (unsigned i = 0; i < 9600; ++i) e += double(l[i]) * l[i] + double(r[i]) * r[i];
    ms_engine_destroy(engine);
    return e;
}
struct Audio {
    std::vector<float> l, r;
};
constexpr unsigned frames = 48000 * 3;
Audio render(int band, bool legacy = false, bool chunks = false, bool fallback = false) {
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    d.max_sources = 1;
    d.max_hrtf_voices = 0;
    d.ambisonic_order = 1;
    d.limiter = 0;
    ms_engine *engine = nullptr;
    check(ms_engine_create(&d, &engine) == MS_OK, "create shared-mix engine");
    Audio audio;
    audio.l.resize(frames);
    audio.r.resize(frames);
    if (!engine)
        return audio;
    ms_engine_set_hrtf(engine, referenceHrtf);
    ms_source source;
    ms_source_create(engine, &source);
    ms_source_params p;
    ms_source_params_default(&p);
    p.position = {0, 0, -2};
    p.mode = fallback ? MS_SPATIAL_HRTF : MS_SPATIAL_AMBISONIC;
    p.air_absorption = 0;
    p.doppler = 0;
    ms_source_set_params(engine, source, &p);
    Noise input;
    ms_source_set_callback(engine, source, noise, &input);
    if (band >= -1) {
        if (legacy) {
            ms_reflection_tap tap{};
            tap.delay_seconds = .04f;
            tap.direction = {1, 0, 0};
            std::fill_n(tap.gain, 3, 1.f);
            check(ms_source_set_reflections(engine, source, &tap, 1) == MS_OK, "legacy tap");
        } else {
            ms_reflection_tap_octave tap{};
            tap.delay_seconds = .04f;
            tap.direction = {1, 0, 0};
            if (band == -1)
                std::fill_n(tap.gain, 8, 1.f);
            else
                tap.gain[band] = 1;
            check(ms_source_set_reflections_octave(engine, source, &tap, 1) == MS_OK, "octave tap");
        }
    }
    ms_source_play(engine, source, 0);
    ms_engine_commit(engine);
    if (chunks) {
        unsigned at = 0;
        while (at < frames) {
            unsigned n = std::min(frames - at, 97u + (at % 631));
            ms_engine_render(engine, audio.l.data() + at, audio.r.data() + at, n);
            at += n;
        }
    } else
        ms_engine_render(engine, audio.l.data(), audio.r.data(), frames);
    ms_engine_destroy(engine);
    return audio;
}
void subtract(Audio &a, const Audio &b) {
    for (unsigned i = 0; i < frames; ++i) {
        a.l[i] -= b.l[i];
        a.r[i] -= b.r[i];
    }
}
double energy(const Audio &a) {
    double e = 0;
    for (unsigned i = 48000; i < frames; ++i)
        e += double(a.l[i]) * a.l[i] + double(a.r[i]) * a.r[i];
    return e;
}
} // namespace
int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    check(ms_hrtf_create_sphere(.0875f, 48000, &referenceHrtf) == MS_OK, "shared reference HRTF");
    auto dry = render(-2), flat = render(-1), legacy = render(-1, true), chunked = render(-1, false, true),
         fallback = render(-1, false, false, true);
    check(dry.l == legacy.l && dry.r == legacy.r, "legacy shared-source behavior unchanged");
    double chunkError = 0, fallbackError = 0;
    for (unsigned n = 0; n < frames; ++n) {
        chunkError = std::max(chunkError, double(std::abs(flat.l[n] - chunked.l[n])));
        fallbackError = std::max(fallbackError, double(std::abs(flat.l[n] - fallback.l[n])));
    }
    std::printf("max differences chunk %.9g fallback %.9g\n", chunkError, fallbackError);
    check(flat.l == chunked.l && flat.r == chunked.r, "octave render bit-identical across host chunks");
    check(flat.l == fallback.l && flat.r == fallback.r, "voice-budget fallback retains identical octave reflections");
    subtract(flat, dry);
    check(energy(flat) > 1e-4, "shared-mix source produces reflected sound without a direct voice");
    const float hz[] = {62.5f, 125, 250, 500, 1000, 2000, 4000, 8000};
    float flatLevels[8];
    ms_eval_band_levels(flat.l.data() + 48000, frames - 48000, 48000, hz, 8, 1.f / 3, flatLevels);
    for (int band : {0, 3, 7}) {
        auto isolated = render(band);
        subtract(isolated, dry);
        float level[8];
        check(ms_eval_band_levels(isolated.l.data() + 48000, frames - 48000, 48000, hz, 8, 1.f / 3, level) == MS_OK,
              "measure isolated octave");
        const int far = band < 4 ? 7 : 0;
        const float nearGain = level[band] - flatLevels[band], farGain = level[far] - flatLevels[far];
        std::printf("band %d own %.2f dB far %.2f dB\n", band, nearGain, farGain);
        check(nearGain > -15.f && farGain < nearGain - 20.f, "octave gains independently suppress distant bands");
    }
    const double rested = energyAfterRest();
    std::printf("energy after a rested tap returns to a silent source %.3g\n", rested);
    check(rested >= 0 && rested < 1e-12, "a returning octave tap starts from silence, not from rows written before its rest");
    ms_engine_desc desc;
    ms_engine_desc_default(&desc);
    desc.max_sources = 1;
    desc.max_hrtf_voices = 0;
    ms_engine *e = nullptr;
    ms_engine_create(&desc, &e);
    ms_source s;
    ms_source_create(e, &s);
    ms_reflection_tap_octave t{};
    t.gain[7] = std::numeric_limits<float>::quiet_NaN();
    check(ms_source_set_reflections_octave(e, s, &t, 1) == MS_ERR_INVALID_ARGUMENT, "reject nonfinite eighth-band gain");
    check(ms_source_set_reflections_octave(e, s, nullptr, 1) == MS_ERR_INVALID_ARGUMENT, "reject missing taps");
    check(ms_source_set_reflections_octave(e, s, nullptr, 0) == MS_OK, "empty octave list accepted");
    check(ms_source_set_reflections(e, s, nullptr, 0) == MS_OK, "legacy setter restores gate");
    ms_engine_destroy(e);
    ms_hrtf_release(referenceHrtf);
    std::printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
