// SPDX-License-Identifier: Apache-2.0
// Radio voice: band-limited channel, soft clipping, carrier hiss and squelch bursts. See marathon_spatial_radio.h.
#include "marathon_spatial/marathon_spatial_radio.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <new>
#include <vector>

namespace {

constexpr double kTwoPi = 6.283185307179586;
// Fourth-order Butterworth as two second-order sections: Q = 1 / (2 cos(pi/8)) and 1 / (2 cos(3 pi/8)).
constexpr std::array<double, 2> kButterworthQ{0.5411961001461970, 1.3065629648763766};

struct Biquad {
    double b0{1}, b1{}, b2{}, a1{}, a2{}, z1{}, z2{};
    double run(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    // RBJ cookbook high- and low-pass.
    void set(double hz, double q, double rate, bool high) noexcept {
        const double w = kTwoPi * hz / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q), a0 = 1 + alpha;
        const double k = high ? (1 + c) / 2 : (1 - c) / 2;
        b0 = k / a0; b1 = (high ? -2 : 2) * k / a0; b2 = k / a0; a1 = -2 * c / a0; a2 = (1 - alpha) / a0;
    }
    void clear() noexcept { z1 = z2 = 0; }
    [[nodiscard]] double magnitude(double w) const noexcept {
        const std::complex<double> z1c = std::polar(1.0, -w), z2c = std::polar(1.0, -2 * w);
        return std::abs((b0 + b1 * z1c + b2 * z2c) / (1.0 + a1 * z1c + a2 * z2c));
    }
};

float pick(float v, float lo, float hi, float fallback) noexcept { return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; }

ms_radio_params sanitised(const ms_radio_params* in, double rate) noexcept {
    ms_radio_params d;
    ms_radio_params_default(&d);
    if (!in) return d;
    ms_radio_params p = *in;
    const float nyquistCap = float(rate * 0.45);
    p.low_hz = pick(p.low_hz, 20.0f, nyquistCap * 0.5f, d.low_hz);
    p.high_hz = pick(p.high_hz, p.low_hz * 1.25f, nyquistCap, std::min(d.high_hz, nyquistCap));
    p.drive = pick(p.drive, 1.0f, 20.0f, d.drive);
    p.distortion = pick(p.distortion, 0.0f, 1.0f, d.distortion);
    p.hiss_db = pick(p.hiss_db, -200.0f, 0.0f, d.hiss_db);
    p.squelch_db = pick(p.squelch_db, -200.0f, 0.0f, d.squelch_db);
    p.squelch_open_ms = pick(p.squelch_open_ms, 0.0f, 1000.0f, d.squelch_open_ms);
    p.squelch_close_ms = pick(p.squelch_close_ms, 0.0f, 1000.0f, d.squelch_close_ms);
    p.output_gain = pick(p.output_gain, 0.0f, 16.0f, d.output_gain);
    return p;
}

float level(float db) noexcept { return db <= -120.0f ? 0.0f : float(std::pow(10.0, db / 20.0)); }

}  // namespace

struct ms_radio {
    double rate{48000};
    ms_radio_params params{};
    std::array<Biquad, 2> high{}, low{};
    float hiss{}, burst{};
    std::uint32_t noise{1};
    bool open{};
    // The burst playing: its length and how far into it, in frames (length 0: none). closing: the channel shuts at its end.
    std::uint32_t burstLength{}, burstAt{};
    bool closing{};

    void design() noexcept {
        for (std::size_t i = 0; i < 2; ++i) {
            high[i].set(params.low_hz, kButterworthQ[i], rate, true);
            low[i].set(params.high_hz, kButterworthQ[i], rate, false);
        }
        // The levels are what comes out of the band: uniform white noise has an RMS of 1/sqrt(3) and the band keeps
        // (high - low) / (rate / 2) of its power, so the generator is scaled up by both.
        const double inBand = std::sqrt(3.0 * (rate / 2) / std::max(1.0, double(params.high_hz - params.low_hz)));
        hiss = float(level(params.hiss_db) * inBand);
        burst = float(level(params.squelch_db) * inBand);
    }
    float white() noexcept {  // xorshift32, uniform in [-1, 1)
        noise ^= noise << 13; noise ^= noise >> 17; noise ^= noise << 5;
        return float(double(noise) / 2147483648.0 - 1.0);
    }
    void startBurst(double ms, bool close) noexcept {
        burstLength = std::uint32_t(std::lround(ms * 1e-3 * rate));
        burstAt = 0;
        closing = close;
        if (!burstLength && close) open = false;
    }
    // A squelch burst's envelope: 1.5 ms rise, then a quadratic fall to zero at its end.
    [[nodiscard]] float envelope() const noexcept {
        const double t = double(burstAt), rise = std::max(1.0, 1.5e-3 * rate), n = double(burstLength);
        const double up = std::min(1.0, t / rise), down = 1.0 - t / n;
        return float(up * down * down);
    }
    void process(float* x, std::uint32_t frames) noexcept {
        const double drive = params.drive, mix = params.distortion, gain = params.output_gain;
        for (std::uint32_t n = 0; n < frames; ++n) {
            double s = x[n];
            if (open || burstLength) {
                const float w = white();
                double add = open ? hiss * w : 0.0;
                if (burstLength) {
                    add += burst * envelope() * w;
                    if (++burstAt >= burstLength) {
                        burstLength = 0;
                        if (closing) open = false;
                    }
                }
                s += add;
            }
            for (auto& f : high) s = f.run(s);
            for (auto& f : low) s = f.run(s);
            const double clipped = std::tanh(drive * s) / drive;  // unity gain for small signals, peaks rounded off
            x[n] = float(gain * ((1.0 - mix) * s + mix * clipped));
        }
    }
};

extern "C" {

void ms_radio_params_default(ms_radio_params* p) {
    if (!p) return;
    p->low_hz = 300.0f;
    p->high_hz = 3000.0f;
    p->drive = 3.0f;
    p->distortion = 0.3f;
    p->hiss_db = -46.0f;
    p->squelch_db = -16.0f;
    p->squelch_open_ms = 40.0f;
    p->squelch_close_ms = 110.0f;
    p->output_gain = 1.0f;
    p->seed = 0x5eedu;
}

ms_status ms_radio_create(float sample_rate, const ms_radio_params* params, ms_radio** radio) {
    if (!radio || !std::isfinite(sample_rate) || sample_rate < 8000.0f || sample_rate > 384000.0f) return MS_ERR_INVALID_ARGUMENT;
    auto* r = new (std::nothrow) ms_radio;
    if (!r) return MS_ERR_OUT_OF_MEMORY;
    r->rate = sample_rate;
    r->params = sanitised(params, r->rate);
    r->noise = r->params.seed ? r->params.seed : 1u;
    r->design();
    *radio = r;
    return MS_OK;
}

void ms_radio_destroy(ms_radio* radio) { delete radio; }

ms_status ms_radio_set_params(ms_radio* radio, const ms_radio_params* params) {
    if (!radio || !params) return MS_ERR_INVALID_ARGUMENT;
    radio->params = sanitised(params, radio->rate);
    radio->design();  // coefficients only: the sections keep their state
    return MS_OK;
}

void ms_radio_reset(ms_radio* radio) {
    if (!radio) return;
    for (auto& f : radio->high) f.clear();
    for (auto& f : radio->low) f.clear();
    radio->noise = radio->params.seed ? radio->params.seed : 1u;
    radio->open = radio->closing = false;
    radio->burstLength = radio->burstAt = 0;
}

ms_status ms_radio_key(ms_radio* radio, int open) {
    if (!radio) return MS_ERR_INVALID_ARGUMENT;
    if (open) {
        radio->open = true;
        radio->startBurst(radio->params.squelch_open_ms, false);
    } else if (radio->open) {
        radio->startBurst(radio->params.squelch_close_ms, true);
    }
    return MS_OK;
}

ms_status ms_radio_process(ms_radio* radio, float* mono, uint32_t frames) {
    if (!radio || (!mono && frames)) return MS_ERR_INVALID_ARGUMENT;
    radio->process(mono, frames);
    return MS_OK;
}

ms_status ms_radio_voice_clip(float sample_rate, const ms_radio_params* params, const float* in, uint32_t frames, float* out) {
    if ((!in || !out) && frames) return MS_ERR_INVALID_ARGUMENT;
    ms_radio* r = nullptr;
    if (const auto s = ms_radio_create(sample_rate, params, &r); s != MS_OK) return s;
    if (in != out) std::copy(in, in + frames, out);
    // The bursts share the clip: the opening one takes at most a third of it, the closing one at most half.
    const double ms = 1000.0 * double(frames) / r->rate;
    ms_radio_params fitted = r->params;
    fitted.squelch_open_ms = float(std::min<double>(fitted.squelch_open_ms, ms / 3));
    fitted.squelch_close_ms = float(std::min<double>(fitted.squelch_close_ms, ms / 2));
    r->params = fitted;
    const auto closeFrames = std::uint32_t(std::lround(fitted.squelch_close_ms * 1e-3 * r->rate));
    const std::uint32_t closeAt = frames > closeFrames ? frames - closeFrames : 0;
    (void)ms_radio_key(r, 1);
    r->process(out, closeAt);
    (void)ms_radio_key(r, 0);
    r->process(out + closeAt, frames - closeAt);
    ms_radio_destroy(r);
    return MS_OK;
}

float ms_radio_response_db(const ms_radio* radio, float hz) {
    if (!radio || !std::isfinite(hz) || hz <= 0) return -300.0f;
    const double w = kTwoPi * double(hz) / radio->rate;
    double m = 1;
    for (const auto& f : radio->high) m *= f.magnitude(w);
    for (const auto& f : radio->low) m *= f.magnitude(w);
    return float(20.0 * std::log10(std::max(m, 1e-15)));
}

}  // extern "C"
