// SPDX-License-Identifier: Apache-2.0
// Virtual bass: the missing fundamental for small speakers. See marathon_spatial_bass.h.
#include "marathon_spatial/marathon_spatial_bass.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <new>

namespace {

constexpr double kTwoPi = 6.283185307179586;

struct Biquad {
    double b0{1}, b1{}, b2{}, a1{}, a2{}, z1{}, z2{};
    double run(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void set(double hz, double q, double rate, bool high) noexcept {
        const double w = kTwoPi * std::min(hz, rate * 0.45) / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q), a0 = 1 + alpha;
        const double k = high ? (1 + c) / 2 : (1 - c) / 2;
        b0 = k / a0; b1 = (high ? -2 : 2) * k / a0; b2 = k / a0; a1 = -2 * c / a0; a2 = (1 - alpha) / a0;
    }
    void clear() noexcept { z1 = z2 = 0; }
};

float clampf(float v, float lo, float hi, float fallback) noexcept { return std::clamp(std::isfinite(v) ? v : fallback, lo, hi); }

ms_virtual_bass_params sanitised(ms_virtual_bass_params p, double rate) noexcept {
    ms_virtual_bass_params d;
    ms_virtual_bass_params_default(&d);
    p.cutoff_hz = clampf(p.cutoff_hz, 30.0f, std::min(2000.0f, float(rate * 0.1)), d.cutoff_hz);
    p.amount = clampf(p.amount, 0.0f, 8.0f, d.amount);
    for (int i = 0; i < 3; ++i) p.harmonic[i] = clampf(p.harmonic[i], 0.0f, 4.0f, d.harmonic[i]);
    p.keep_low = clampf(p.keep_low, 0.0f, 1.0f, d.keep_low);
    return p;
}

}  // namespace

struct ms_virtual_bass {
    double rate;
    std::atomic<std::uint32_t> sequence{0};
    ms_virtual_bass_params pending{};
    std::uint32_t seen{0};
    ms_virtual_bass_params params{};
    // Fourth-order Linkwitz-Riley pairs: the low band for the generator, and each channel split so its low part can be turned down.
    std::array<Biquad, 2> low{};
    std::array<std::array<Biquad, 2>, 2> channelLow{}, channelHigh{};
    Biquad harmonicsHigh{}, harmonicsLow{};
    double power{}, smoothing{};

    ms_virtual_bass(double r, const ms_virtual_bass_params& p) noexcept : rate(r) {
        params = pending = sanitised(p, r);
        design();
    }
    void design() noexcept {
        const double fc = params.cutoff_hz;
        // Two Butterworth sections in series are Linkwitz-Riley when both have Q 0.7071; the sum of low and high is then all-pass.
        for (Biquad& q : low) q.set(fc, 0.70710678, rate, false);
        for (auto& channel : channelLow) for (Biquad& q : channel) q.set(fc, 0.70710678, rate, false);
        for (auto& channel : channelHigh) for (Biquad& q : channel) q.set(fc, 0.70710678, rate, true);
        harmonicsHigh.set(fc * 0.5, 0.70710678, rate, true);   // takes out the generator's DC and anything under the lowest harmonic of use
        harmonicsLow.set(fc * 4.0, 0.70710678, rate, false);   // nothing above the fourth harmonic of the cut-off
        smoothing = 1.0 - std::exp(-1.0 / (0.03 * rate));
    }
    void reset() noexcept {
        for (Biquad& q : low) q.clear();
        for (auto& channel : channelLow) for (Biquad& q : channel) q.clear();
        for (auto& channel : channelHigh) for (Biquad& q : channel) q.clear();
        harmonicsHigh.clear();
        harmonicsLow.clear();
        power = 0;
    }
    void process(float* left, float* right, std::uint32_t frames) noexcept {
        const std::uint32_t before = sequence.load(std::memory_order_acquire);
        if (before != seen && (before & 1u) == 0) {
            const ms_virtual_bass_params copy = pending;
            if (sequence.load(std::memory_order_acquire) == before) {
                params = copy;
                seen = before;
                design();
            }
        }
        const double amount = params.amount, keep = params.keep_low;
        const double h2 = params.harmonic[0], h3 = params.harmonic[1], h4 = params.harmonic[2];
        const bool split = keep < 1.0;
        for (std::uint32_t n = 0; n < frames; ++n) {
            const double l = left[n], r = right ? right[n] : l;
            const double bass = low[1].run(low[0].run(0.5 * (l + r)));
            // The band's amplitude from its mean square: a peak follower's ripple would put some of the fundamental back.
            power += smoothing * (bass * bass - power);
            const double envelope = std::sqrt(2.0 * power);
            // Chebyshev polynomials of the band at unit level: for one tone, exactly its 2nd, 3rd and 4th harmonics.
            const double x = envelope > 1e-3 ? std::clamp(bass / envelope, -1.0, 1.0) : 0.0;
            const double x2 = x * x;
            const double made = envelope * (h2 * (2 * x2 - 1) + h3 * (4 * x2 - 3) * x + h4 * (8 * x2 * (x2 - 1) + 1));
            const double harmonics = amount * harmonicsLow.run(harmonicsHigh.run(made));
            double outLeft = l, outRight = r;
            if (split) {
                outLeft = channelHigh[0][1].run(channelHigh[0][0].run(l)) + keep * channelLow[0][1].run(channelLow[0][0].run(l));
                if (right) outRight = channelHigh[1][1].run(channelHigh[1][0].run(r)) + keep * channelLow[1][1].run(channelLow[1][0].run(r));
            }
            left[n] = static_cast<float>(outLeft + harmonics);
            if (right) right[n] = static_cast<float>(outRight + harmonics);
        }
        const auto flush = [](double& v) noexcept { if (std::fabs(v) < 1e-30) v = 0; };
        for (Biquad* q : {&low[0], &low[1], &harmonicsHigh, &harmonicsLow, &channelLow[0][0], &channelLow[0][1], &channelLow[1][0],
                          &channelLow[1][1], &channelHigh[0][0], &channelHigh[0][1], &channelHigh[1][0], &channelHigh[1][1]}) {
            flush(q->z1);
            flush(q->z2);
        }
        flush(power);
    }
};

extern "C" {

void ms_virtual_bass_params_default(ms_virtual_bass_params* p) {
    if (!p) return;
    p->cutoff_hz = 160.0f;
    p->amount = 1.0f;
    p->harmonic[0] = 1.0f; p->harmonic[1] = 0.6f; p->harmonic[2] = 0.35f;
    p->keep_low = 1.0f;
}

ms_status ms_virtual_bass_params_preset(ms_virtual_bass_preset preset, ms_virtual_bass_params* p) {
    if (!p || preset < 0 || preset >= MS_VIRTUAL_BASS_PRESET_COUNT) return MS_ERR_INVALID_ARGUMENT;
    ms_virtual_bass_params_default(p);
    if (preset == MS_VIRTUAL_BASS_DESKTOP) { p->cutoff_hz = 90.0f; p->amount = 0.7f; }
    if (preset == MS_VIRTUAL_BASS_CONTROLLER) { p->cutoff_hz = 450.0f; p->keep_low = 0.0f; }
    return MS_OK;
}

ms_status ms_virtual_bass_create(float sample_rate, const ms_virtual_bass_params* params, ms_virtual_bass** bass) {
    if (!bass) return MS_ERR_INVALID_ARGUMENT;
    *bass = nullptr;
    if (!(sample_rate >= 8000.0f && sample_rate <= 384000.0f)) return MS_ERR_INVALID_ARGUMENT;
    ms_virtual_bass_params chosen;
    if (params) chosen = *params;
    else ms_virtual_bass_params_default(&chosen);
    ms_virtual_bass* made = new (std::nothrow) ms_virtual_bass(sample_rate, chosen);
    if (!made) return MS_ERR_OUT_OF_MEMORY;
    *bass = made;
    return MS_OK;
}

void ms_virtual_bass_destroy(ms_virtual_bass* bass) { delete bass; }

ms_status ms_virtual_bass_set_params(ms_virtual_bass* bass, const ms_virtual_bass_params* params) {
    if (!bass || !params) return MS_ERR_INVALID_ARGUMENT;
    const ms_virtual_bass_params clean = sanitised(*params, bass->rate);
    const std::uint32_t start = bass->sequence.load(std::memory_order_relaxed);
    bass->sequence.store(start + 1, std::memory_order_release);
    bass->pending = clean;
    bass->sequence.store(start + 2, std::memory_order_release);
    return MS_OK;
}

ms_status ms_virtual_bass_process(ms_virtual_bass* bass, float* left, float* right, uint32_t frames) {
    if (!bass || !left) return MS_ERR_INVALID_ARGUMENT;
    bass->process(left, right, frames);
    return MS_OK;
}

void ms_virtual_bass_reset(ms_virtual_bass* bass) {
    if (bass) bass->reset();
}

}  // extern "C"
