// Offline signed-coherence regressions. No output device is opened.
#include "acoustics/LateFieldDecoder.hpp"
#include "acoustics/LateReverb.hpp"
#include "marathon_spatial/marathon_spatial_acoustics.h"
#include "marathon_spatial/marathon_spatial_eval.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <numbers>
#include <vector>
using namespace mspatial::acoustics;
namespace {
int failures = 0;
void check(bool pass, const char *what) {
    if (!pass)
        ++failures;
    std::printf("%s %s\n", pass ? "ok" : "FAIL", what);
}
struct Noise {
    unsigned seed = 12345;
    float next() {
        seed = seed * 1664525u + 1013904223u;
        return (float(seed >> 8) / 8388608.f - 1.f) * .1f;
    }
};
constexpr unsigned frames = 48000 * 12;
void late(ms_hrtf *hrtf, bool fine, std::vector<float> &l, std::vector<float> &r) {
    LateReverbNetwork network;
    LateReverbConfig config;
    config.rooms = 1;
    config.links = 0;
    network.prepare(config);
    auto snapshot = std::make_unique<AcousticSnapshot>();
    snapshot->roomCount = 1;
    auto &room = snapshot->rooms[0];
    room.active = true;
    room.volume = 500.f;
    room.t60.fill(1.5f);
    room.decayRate.fill(6.f * std::numbers::ln10_v<float> / 1.5f);
    network.apply(*snapshot);
    float c[21];
    check(ms_hrtf_diffuse_coherence(hrtf, fine ? ms_late_coherence_third_octave_hz : ms_late_coherence_hz, fine ? 21 : 6,
                                    c) == MS_OK,
          "HRTF reference");
    if (fine)
        network.setThirdOctaveCoherence(c);
    else
        network.setCoherence(c);
    std::vector<float> input(frames);
    Noise noise;
    for (auto &v : input)
        v = noise.next();
    l.resize(frames);
    r.resize(frames);
    const float *ins[] = {input.data()};
    float *ls[] = {l.data()};
    float *rs[] = {r.data()};
    network.process(ins, ls, rs, frames);
}
unsigned diffuse(void *user, float *out, unsigned channels, unsigned count) {
    auto &noise = *static_cast<Noise *>(user);
    for (unsigned n = 0; n < count; ++n)
        for (unsigned c = 0; c < channels; ++c)
            out[n * channels + c] = noise.next() * (c ? 0.577350269f : 1.f);
    return count;
}
void foa(ms_hrtf *hrtf, unsigned method, std::vector<float> &l, std::vector<float> &r) {
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    d.ambisonic_order = 1;
    d.binaural_decoder = method;
    d.limiter = 0;
    d.max_sources = 1;
    d.max_hrtf_voices = 1;
    d.max_beds = 1;
    ms_engine *e = nullptr;
    check(ms_engine_create(&d, &e) == MS_OK, "FOA engine");
    if (!e)
        return;
    check(ms_engine_set_hrtf(e, hrtf) == MS_OK, "FOA HRTF");
    ms_bed bed;
    Noise noise;
    check(ms_bed_create(e, &bed) == MS_OK, "FOA bed");
    ms_bed_set_callback(e, bed, diffuse, &noise, 1);
    ms_bed_play(e, bed, 0);
    ms_engine_commit(e);
    l.resize(frames);
    r.resize(frames);
    ms_engine_render(e, l.data(), r.data(), frames);
    ms_engine_destroy(e);
}
void gates(ms_hrtf *hrtf) {
    check(ms_acoustics_set_convolution_hrtf(nullptr, hrtf) == MS_ERR_INVALID_ARGUMENT, "null acoustics rejected");
    ms_acoustics_config config;
    ms_acoustics_config_default(&config);
    config.convolution_seconds = 0;
    config.energy_paths = 0;
    ms_acoustics *acoustics = ms_acoustics_create(&config);
    check(acoustics != nullptr, "acoustics C API");
    if (acoustics) {
        check(ms_acoustics_set_convolution_hrtf(acoustics, hrtf) == MS_OK, "C API enables dedicated decoder");
        check(ms_acoustics_set_convolution_hrtf(acoustics, nullptr) == MS_OK, "C API restores legacy decoder");
        ms_acoustics_destroy(acoustics);
    }
    LateReverbConfig cfg;
    cfg.rooms = 1;
    cfg.links = 0;
    LateReverbNetwork baseline, gated;
    baseline.prepare(cfg);
    gated.prepare(cfg);
    auto state = std::make_unique<AcousticSnapshot>();
    state->roomCount = 1;
    state->rooms[0].active = true;
    state->rooms[0].volume = 500;
    state->rooms[0].decayRate.fill(10.f);
    baseline.apply(*state);
    gated.apply(*state);
    float c[21]{};
    gated.setThirdOctaveCoherence(c);
    gated.setCoherence(nullptr);
    std::vector<float> input(48000), bl(48000), br(48000), gl(48000), gr(48000);
    input[0] = 1;
    const float *ins[] = {input.data()};
    float *lb[] = {bl.data()};
    float *rb[] = {br.data()};
    float *lg[] = {gl.data()};
    float *rg[] = {gr.data()};
    baseline.process(ins, lb, rb, 48000);
    gated.process(ins, lg, rg, 48000);
    check(bl == gl && br == gr, "legacy NULL disables fine mode bit-identically");
    gated.setCoherence(c);
    gated.setThirdOctaveCoherence(nullptr);
    baseline.reset();
    gated.reset();
    baseline.apply(*state);
    gated.apply(*state);
    baseline.process(ins, lb, rb, 48000);
    gated.process(ins, lg, rg, 48000);
    check(bl == gl && br == gr, "fine NULL disables legacy mode bit-identically");
}
void run(ms_hrtf *hrtf, const char *name) {
    std::printf("SET %s\n", name);
    const float *hz = ms_late_coherence_third_octave_hz;
    float ref[21];
    ms_hrtf_diffuse_coherence(hrtf, hz, 21, ref);
    std::vector<float> l, r;
    float c[21];
    double legacyEnergy = 0;
    for (bool fine : {false, true}) {
        late(hrtf, fine, l, r);
        check(ms_eval_coherence(l.data() + 48000, r.data() + 48000, frames - 48000, 48000, hz, 21, 1.f / 3, c) == MS_OK,
              "Welch FDN evaluation");
        double energy = 0;
        for (unsigned n = 48000; n < frames; ++n)
            energy += double(l[n]) * l[n] + double(r[n]) * r[n];
        if (!fine)
            legacyEnergy = energy;
        else {
            const double db = 10 * std::log10(energy / legacyEnergy);
            std::printf("FDN fine/legacy broadband level %.4f dB\n", db);
            check(std::isfinite(db) && std::abs(db) < .5, "fine mode broadband level within 0.5 dB of legacy");
        }
        float worst = 0;
        for (unsigned b = 3; b <= 9; ++b) {
            const float error = std::abs(c[b] - ref[b]);
            worst = std::max(worst, error);
            std::printf("FDN %s %.2f reference %.4f measured %.4f error %.4f\n", fine ? "third" : "legacy", hz[b], ref[b],
                        c[b], error);
        }
        std::printf("FDN %s worst %.4f\n", fine ? "third" : "legacy", worst);
        if (fine)
            check(worst <= .1f, "third-octave 200–800 Hz error <= 0.1");
    }
    {
        LateFieldDecoder decoder;
        check(decoder.prepare(hrtf, 48000), "full-band tail decoder design");
        std::array<std::vector<float>, 4> input;
        Noise noise;
        for (auto &channel : input)
            channel.resize(frames);
        for (unsigned n = 0; n < frames; ++n)
            for (unsigned k = 0; k < 4; ++k)
                input[k][n] = noise.next() * (k ? .577350269f : 1.f);
        float *foaInput[] = {input[0].data(), input[1].data(), input[2].data(), input[3].data()};
        l.assign(frames, 0.f);
        r.assign(frames, 0.f);
        decoder.process(foaInput, l.data(), r.data(), frames);
        check(ms_eval_coherence(l.data() + 48000, r.data() + 48000, frames - 48000, 48000, hz, 21, 1.f / 3, c) == MS_OK,
              "Welch dedicated tail evaluation");
        float worst = 0;
        for (unsigned b = 9; b <= 14; ++b) {
            worst = std::max(worst, std::abs(c[b] - ref[b]));
            std::printf("TAIL %.2f reference %.4f measured %.4f\n", hz[b], ref[b], c[b]);
        }
        std::printf("TAIL worst 0.8–2.5k %.4f\n", worst);
        check(worst <= .1f, "dedicated tail signed coherence error <= 0.1");
    }
    for (unsigned method :
         {MS_BINAURAL_DECODER_LEAST_SQUARES, MS_BINAURAL_DECODER_MAGLS, MS_BINAURAL_DECODER_MAGLS_COVARIANCE}) {
        foa(hrtf, method, l, r);
        check(ms_eval_coherence(l.data() + 48000, r.data() + 48000, frames - 48000, 48000, hz, 21, 1.f / 3, c) == MS_OK,
              "Welch FOA evaluation");
        float worst = 0;
        for (unsigned b = 9; b <= 14; ++b) {
            worst = std::max(worst, std::abs(c[b] - ref[b]));
            std::printf("FOA method %u %.2f reference %.4f measured %.4f\n", method, hz[b], ref[b], c[b]);
        }
        std::printf("FOA method %u worst 0.8–2.5k %.4f\n", method, worst);
    }
}
} // namespace
int main(int argc, char **argv) {
    ms_hrtf *h = nullptr;
    check(ms_hrtf_create_sphere(.0875f, 48000, &h) == MS_OK, "sphere");
    if (h) {
        gates(h);
        run(h, "sphere");
        ms_hrtf_release(h);
    }
    for (int i = 1; i < argc; ++i) {
        h = nullptr;
        check(ms_hrtf_load(argv[i], 48000, &h) == MS_OK, "measured HRTF load");
        if (h) {
            run(h, argv[i]);
            ms_hrtf_release(h);
        }
    }
    return failures ? 1 : 0;
}
