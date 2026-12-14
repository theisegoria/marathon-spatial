// The objective evaluation harness against signals whose answers are known in closed form, then against the vendored HRTF sets.
// Renders into memory; no device opens.
#include "marathon_spatial/marathon_spatial_eval.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

#include "hrtf/HrtfSet.hpp"

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
constexpr float kRate = 48000.0f;
constexpr double kPi = 3.14159265358979323846;
std::vector<float> noise(std::size_t n, unsigned seed) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> g(0.0f, 0.3f);
    std::vector<float> x(n);
    for (float& v : x) v = g(rng);
    return x;
}
std::string dataPath(const char* name) {
    const char* dir = std::getenv("MS_TEST_HRTF_DIR") ? std::getenv("MS_TEST_HRTF_DIR") : MS_DATA_DIR;
    return std::string(dir) + "/" + name;
}

void coherenceAndIacc() {
    std::printf("== coherence and IACC\n");
    const std::size_t n = 1 << 18;
    const auto a = noise(n, 1), b = noise(n, 2);
    float centres[40];
    const std::uint32_t bands = ms_eval_third_octaves(100.0f, 8000.0f, centres, 40);
    check(bands == 20, "20 third-octave centres from 100 Hz to 8 kHz");
    std::vector<float> same(bands), independent(bands), delayed(bands);
    check(ms_eval_coherence(a.data(), a.data(), n, kRate, centres, bands, 1.0f / 3.0f, same.data()) == MS_OK, "coherence of a signal with itself");
    check(ms_eval_coherence(a.data(), b.data(), n, kRate, centres, bands, 1.0f / 3.0f, independent.data()) == MS_OK, "of two independent noises");
    // Right is left 0.25 ms later: coherence cos(2 pi f tau), averaged over the band.
    const std::size_t lag = 12;
    std::vector<float> late(n, 0.0f);
    for (std::size_t i = lag; i < n; ++i) late[i] = a[i - lag];
    check(ms_eval_coherence(a.data(), late.data(), n, kRate, centres, bands, 1.0f / 3.0f, delayed.data()) == MS_OK, "of a delayed copy");
    double worstSame = 0, worstIndependent = 0, worstDelayed = 0;
    for (std::uint32_t k = 0; k < bands; ++k) {
        worstSame = std::max(worstSame, std::abs(same[k] - 1.0));
        worstIndependent = std::max(worstIndependent, std::abs(double(independent[k])));
        // The band average of cos(2 pi f tau) over a third octave.
        const double lo = centres[k] * std::pow(2.0, -1.0 / 6.0), hi = centres[k] * std::pow(2.0, 1.0 / 6.0), tau = lag / kRate;
        const double expected = (std::sin(2 * kPi * hi * tau) - std::sin(2 * kPi * lo * tau)) / (2 * kPi * tau * (hi - lo));
        worstDelayed = std::max(worstDelayed, std::abs(delayed[k] - expected));
    }
    std::printf("  worst error: self %.4f, independent %.4f, delayed copy %.4f\n", worstSame, worstIndependent, worstDelayed);
    check(worstSame < 1e-4, "a signal is fully coherent with itself in every band");
    check(worstIndependent < 0.1, "independent noises are incoherent within 0.1 in every band");
    check(worstDelayed < 0.1, "a 0.25 ms delay gives the band average of cos(2 pi f tau) within 0.1");
    float iacc = 0, at = 0;
    check(ms_eval_iacc(a.data(), late.data(), 48000, kRate, 0, &iacc, &at) == MS_OK && iacc > 0.99f && std::abs(at - 0.00025f) < 1e-6f,
          "IACC of a delayed copy is 1 at its lag");
    check(ms_eval_iacc(a.data(), b.data(), 48000, kRate, 0, &iacc, nullptr) == MS_OK && iacc < 0.05f, "IACC of independent noise is small");
    check(ms_eval_coherence(a.data(), b.data(), 100, kRate, centres, bands, 0.3f, same.data()) == MS_ERR_INVALID_ARGUMENT, "too short is refused");
}

void decay() {
    std::printf("== decay (ISO 3382)\n");
    // Exponentially decaying noise with T60 = 0.8 s: amplitude falls 60 dB in 0.8 s.
    const double t60 = 0.8;
    const std::size_t n = std::size_t(2.0 * kRate);
    auto ir = noise(n, 3);
    for (std::size_t i = 0; i < n; ++i) ir[i] *= float(std::pow(10.0, -3.0 * (i / kRate) / t60));
    ir[0] = 1.0f;  // a direct sound to start from
    ms_eval_decay d{};
    check(ms_eval_decay_ir(ir.data(), n, kRate, 0.0f, &d) == MS_OK, "broadband decay");
    std::printf("  broadband: EDT %.3f s, T20 %.3f s, T30 %.3f s, C50 %.2f dB, C80 %.2f dB, D50 %.3f, range %.0f dB\n", d.edt_seconds,
                d.t20_seconds, d.t30_seconds, d.c50_db, d.c80_db, d.d50, d.range_db);
    check(std::abs(d.t20_seconds - t60) < 0.04 && std::abs(d.t30_seconds - t60) < 0.04, "T20 and T30 within 5 % of 0.8 s");
    check(std::abs(d.edt_seconds - t60) < 0.08, "EDT within 10 % (the direct sound steepens its start)");
    // C50 of an exponential tail: early energy 1 - e^(-13.8 t / T60) over late e^(-13.8 t / T60), the direct sound being small.
    const double late = std::exp(-13.8155 * 0.05 / t60), c50 = 10 * std::log10((1 - late) / late);
    check(std::abs(d.c50_db - c50) < 0.8, "C50 matches the exponential decay within 0.8 dB");
    ms_eval_decay band{};
    check(ms_eval_decay_ir(ir.data(), n, kRate, 1000.0f, &band) == MS_OK, "the 1 kHz octave");
    std::printf("  1 kHz octave: EDT %.3f s, T20 %.3f s, T30 %.3f s\n", band.edt_seconds, band.t20_seconds, band.t30_seconds);
    check(std::abs(band.t30_seconds - t60) < 0.06, "the 1 kHz octave's T30 within 7.5 % (time-reversed filtering)");
    std::vector<float> shortIr(ir.begin(), ir.begin() + std::size_t(0.2 * kRate));
    ms_eval_decay cut{};
    check(ms_eval_decay_ir(shortIr.data(), shortIr.size(), kRate, 0.0f, &cut) == MS_OK && std::isfinite(cut.edt_seconds) && std::isnan(cut.t30_seconds),
          "a response too short for T30 leaves it NaN and still gives EDT");
}

void colourationAndSeparation() {
    std::printf("== colouration and separation\n");
    std::vector<float> impulse(4096, 0.0f), comb(4096, 0.0f);
    impulse[0] = comb[0] = 1.0f;
    comb[48] = 0.7f;  // an echo 1 ms later: a comb with notches every kHz
    ms_eval_colouration_result flat{}, combed{};
    check(ms_eval_colouration(impulse.data(), 4096, kRate, 100, 10000, &flat) == MS_OK, "an impulse");
    check(ms_eval_colouration(comb.data(), 4096, kRate, 100, 10000, &combed) == MS_OK, "an impulse and its echo");
    std::printf("  impulse: %.3f dB, %.3f dB peak to peak, flatness %.3f; comb: %.2f dB, %.2f dB, %.3f\n", flat.deviation_db,
                flat.peak_to_peak_db, flat.flatness, combed.deviation_db, combed.peak_to_peak_db, combed.flatness);
    check(flat.deviation_db < 0.01f && flat.flatness > 0.999f, "an impulse is flat");
    check(combed.flatness < 0.9f && combed.peak_to_peak_db > 3.0f, "a comb is coloured");
    const std::size_t n = 1 << 16;
    const auto ipsi = noise(n, 4);
    std::vector<float> contra(n);
    for (std::size_t i = 0; i < n; ++i) contra[i] = 0.1f * ipsi[i];
    float centres[3] = {250, 1000, 4000}, sep[3];
    check(ms_eval_separation(ipsi.data(), contra.data(), n, kRate, centres, 3, sep) == MS_OK && std::abs(sep[0] - 20) < 0.01f &&
              std::abs(sep[1] - 20) < 0.01f && std::abs(sep[2] - 20) < 0.01f,
          "a contralateral copy at a tenth is 20 dB of separation in every band");
}

void models() {
    std::printf("== localisation and externalisation models\n");
    ms_hrtf *kemar = nullptr, *ku100 = nullptr, *sphere = nullptr;
    if (ms_hrtf_load(dataPath("sadie2_d2_kemar.mshrtf").c_str(), kRate, &kemar) != MS_OK ||
        ms_hrtf_load(dataPath("sadie2_d1_ku100.mshrtf").c_str(), kRate, &ku100) != MS_OK) {
        check(false, "the vendored SADIE II sets load (Git LFS checked out?)");
        return;
    }
    check(ms_hrtf_create_sphere(0.0875f, kRate, &sphere) == MS_OK, "the sphere head");
    ms_eval_localisation_result own{}, other{}, ball{};
    check(ms_eval_localisation(kemar, kemar, 0, 0, &own) == MS_OK && own.targets > 10, "KEMAR heard with KEMAR's ears, median plane");
    check(ms_eval_localisation(ku100, kemar, 0, 0, &other) == MS_OK && other.targets > 10, "KU 100 heard with KEMAR's ears");
    check(ms_eval_localisation(sphere, kemar, 0, 0, &ball) == MS_OK && ball.targets > 10, "the sphere heard with KEMAR's ears");
    std::printf("  polar error / quadrant errors: own %.1f deg / %.1f %%, KU 100 %.1f / %.1f %%, sphere %.1f / %.1f %% (%u targets)\n",
                own.polar_error_degrees, 100 * own.quadrant_error_rate, other.polar_error_degrees, 100 * other.quadrant_error_rate,
                ball.polar_error_degrees, 100 * ball.quadrant_error_rate, own.targets);
    check(own.quadrant_error_rate < other.quadrant_error_rate && own.quadrant_error_rate < ball.quadrant_error_rate,
          "a listener's own ears confuse less than another head's or a sphere's");
    check(ball.quadrant_error_rate > 0.2f, "a pinna-less sphere confuses front and back often");
    // Externalisation cues: the same direction (30 degrees left, ear level) through the sphere against KEMAR as reference.
    const auto* k = reinterpret_cast<const mspatial::hrtf::HrtfSet*>(kemar);
    const auto* s = reinterpret_cast<const mspatial::hrtf::HrtfSet*>(sphere);
    const auto pair = [](const mspatial::hrtf::HrtfSet* set, std::vector<float>& l, std::vector<float>& r) {
        const double az = 30.0 * kPi / 180.0;  // left: -x; front: -z
        const mspatial::hrtf::Vec3 dir{float(-std::sin(az)), 0.0f, float(-std::cos(az))};
        mspatial::hrtf::Neighbours nb{};
        set->query(dir, nb);
        l.assign(512, 0.0f);
        r.assign(512, 0.0f);
        for (int i = 0; i < 4; ++i) {
            const std::uint32_t d = nb.index[i];
            for (int ear = 0; ear < 2; ++ear) {
                auto& out = ear ? r : l;
                const int delay = int(std::lround(set->delays[d * 2 + ear]));
                for (std::uint32_t t = 0; t < set->taps && delay + t < 512; ++t)
                    out[delay + t] += nb.weight[i] * set->filters[(std::size_t(d) * 2 + ear) * set->taps + t];
            }
        }
    };
    std::vector<float> kl, kr, sl, sr;
    pair(k, kl, kr);
    pair(s, sl, sr);
    ms_eval_externalisation_result same{}, ballExt{};
    check(ms_eval_externalisation(kl.data(), kr.data(), kl.data(), kr.data(), 512, kRate, &same) == MS_OK && same.index > 0.999f &&
              same.msg_db < 1e-3f,
          "a pair identical to its reference has no cue deviation");
    check(ms_eval_externalisation(sl.data(), sr.data(), kl.data(), kr.data(), 512, kRate, &ballExt) == MS_OK, "the sphere against KEMAR");
    std::printf("  sphere against KEMAR at 30 deg: MSG %.2f dB, ISS %.2f dB, IC deviation %.3f, index %.3f\n", ballExt.msg_db, ballExt.iss_db,
                ballExt.ic_deviation, ballExt.index);
    check(ballExt.msg_db > 1.0f && ballExt.index < 0.8f, "the sphere's missing pinna shows as a spectral-gradient deviation");
    ms_hrtf_release(kemar);
    ms_hrtf_release(ku100);
    ms_hrtf_release(sphere);
}

}  // namespace

int main() {
    coherenceAndIacc();
    decay();
    colourationAndSeparation();
    models();
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
