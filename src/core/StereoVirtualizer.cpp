// SPDX-License-Identifier: Apache-2.0
// Stereo virtualizer: plain stereo as two virtual loudspeakers on headphones. See marathon_spatial_virtualizer.h.
//
// The pair is convolved as mid and side, not as left and right: for speaker filters B[speaker][ear],
//   ear = L * B[left][ear] + R * B[right][ear] = M * (B[left][ear] + B[right][ear]) + S * (B[left][ear] - B[right][ear]),
// with M = (L + R) / 2 and S = (L - R) / 2. Width is then a gain on the side convolution, and every path shares one input history.
// The near ear's onset is one sample: every onset delay is baked into the filters by cubic Lagrange interpolation.
#include "marathon_spatial/marathon_spatial_virtualizer.h"

#include <Accelerate/Accelerate.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>

#include "hrtf/HrtfSet.hpp"

namespace {

using mspatial::core::Aligned;
using mspatial::core::Vec3;
using mspatial::hrtf::HrtfSet;

constexpr double kPi = 3.14159265358979323846;
constexpr std::uint32_t kChunk = 256;        // frames rendered at a time
constexpr std::uint32_t kReflections = 6;    // early reflections per speaker
constexpr double kDesignFadeSeconds = 0.03;  // between two filter designs
constexpr double kEnableFadeSeconds = 0.08;  // between the dry input and the virtual speakers, in two stages
constexpr double kPowerSeconds = 0.008;      // power trackers that keep the enable crossfade level
constexpr double kWarmSeconds = 0.025;       // turning on, the filters run this long, still unheard, before the fade
constexpr double kRoomMaxSeconds = 0.05;
constexpr double kSoundSpeed = 343.0, kRoomHeadRadius = 0.0875;

inline HrtfSet* asSet(ms_hrtf* h) { return reinterpret_cast<HrtfSet*>(h); }
inline ms_hrtf* asHandle(HrtfSet* s) { return reinterpret_cast<ms_hrtf*>(s); }

struct Biquad {
    double b0{1}, b1{}, b2{}, a1{}, a2{}, z1{}, z2{};
    double run(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    // Coefficients only: the state carries over, so a redesign under signal does not restart the filter.
    void set(double hz, double rate, bool high) noexcept {
        const double w = 2 * kPi * std::min(hz, rate * 0.45) / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * 0.70710678), a0 = 1 + alpha;
        const double k = high ? (1 + c) / 2 : (1 - c) / 2;
        b0 = k / a0; b1 = (high ? -2 : 2) * k / a0; b2 = k / a0; a1 = -2 * c / a0; a2 = (1 - alpha) / a0;
    }
    void clear() noexcept { z1 = z2 = 0; }
    void flush() noexcept {
        if (std::fabs(z1) < 1e-30) z1 = 0;
        if (std::fabs(z2) < 1e-30) z2 = 0;
    }
};

struct Reflection {
    std::uint32_t delay[2];  // per ear, in frames
    float gain[2];
};

// Everything the render side needs from one set of parameters, apart from the filters. Plain data: copied under the sequence lock.
struct Design {
    ms_virtualizer_params params{};
    std::uint32_t length{1};  // filter taps in use
    float roomGain{};         // room_mix included
    float roomSmoothing{};    // one-pole low-pass on the reflections: the walls' absorption
    Reflection reflections[2][kReflections]{};
};

float clampf(float v, float lo, float hi, float fallback) noexcept { return std::clamp(std::isfinite(v) ? v : fallback, lo, hi); }

ms_virtualizer_params sanitised(ms_virtualizer_params p, double rate) noexcept {
    ms_virtualizer_params d;
    ms_virtualizer_params_default(&d);
    p.angle_degrees = clampf(p.angle_degrees, 10.0f, 45.0f, d.angle_degrees);
    p.room_mix = clampf(p.room_mix, 0.0f, 1.0f, d.room_mix);
    p.width = clampf(p.width, 0.0f, 2.0f, d.width);
    if (!std::isfinite(p.bass_mono_hz)) p.bass_mono_hz = d.bass_mono_hz;
    p.bass_mono_hz = p.bass_mono_hz < 20.0f ? 0.0f : std::clamp(p.bass_mono_hz, 40.0f, std::min(500.0f, float(rate * 0.2)));
    p.enabled = p.enabled ? 1 : 0;
    return p;
}

// One HRIR pair for a direction, interpolated over the set's neighbours. Head frame: +x right, +y up, +z behind.
void hrirPair(const HrtfSet& set, double azimuth, std::uint32_t taps, float* left, float* right, double delay[2]) {
    mspatial::hrtf::Neighbours near{};
    set.query(Vec3(float(std::sin(azimuth)), 0.0f, float(-std::cos(azimuth))), near);
    float* out[2] = {left, right};
    for (int ear = 0; ear < 2; ++ear) {
        std::fill(out[ear], out[ear] + taps, 0.0f);
        delay[ear] = 0;
        for (int i = 0; i < 4; ++i) {
            const float w = near.weight[i];
            if (w <= 0.0f) continue;
            const std::size_t at = std::size_t(near.index[i]) * 2 + ear;
            const float* f = set.filters.data() + at * set.taps;
            for (std::uint32_t t = 0; t < taps; ++t) out[ear][t] += w * f[t];
            if (set.delays.size()) delay[ear] += w * set.delays[at];
        }
    }
}

double magnitudeAt(const float* h, std::uint32_t n, double hz, double rate) {
    std::complex<double> sum = 0;
    const double w = 2 * kPi * hz / rate;
    for (std::uint32_t t = 0; t < n; ++t) sum += double(h[t]) * std::polar(1.0, -w * t);
    return std::abs(sum);
}

// Builds the four mid/side filters ([ear][mid, side][maxTaps]) and the rest of the design. Control thread; allocates.
void buildDesign(const HrtfSet& set, const ms_virtualizer_params& p, double rate, std::uint32_t maxTaps, Design& design, float* filters) {
    design.params = p;
    const std::uint32_t taps = std::min(set.taps, maxTaps);
    std::unique_ptr<float[]> raw(new float[std::size_t(4) * taps]);  // [speaker][ear][taps]
    double delay[2][2];
    const double angle = p.angle_degrees * kPi / 180.0;
    hrirPair(set, -angle, taps, raw.get(), raw.get() + taps, delay[0]);
    hrirPair(set, angle, taps, raw.get() + 2 * taps, raw.get() + 3 * taps, delay[1]);
    double earliest = 1e30, latest = 0;
    for (auto& s : delay) for (double d : s) earliest = std::min(earliest, d);
    for (auto& s : delay) for (double& d : s) { d = 1.0 + (d - earliest); latest = std::max(latest, d); }
    const std::uint32_t full = taps + std::uint32_t(std::ceil(latest)) + 3;
    const std::uint32_t length = std::min(full, maxTaps);
    design.length = length;

    // Each speaker-to-ear response with its onset: a cubic Lagrange fractional delay, so the interaural time difference is not
    // rounded to whole samples.
    std::unique_ptr<float[]> baked(new float[std::size_t(4) * length]());  // [speaker][ear][length]
    for (int s = 0; s < 2; ++s)
        for (int ear = 0; ear < 2; ++ear) {
            const double d = delay[s][ear];
            const int base = int(std::floor(d)) - 1;
            const double frac = d - base;  // in [1, 2): the centred range of a four-point Lagrange interpolator
            double c[4];
            for (int k = 0; k < 4; ++k) {
                c[k] = 1;
                for (int j = 0; j < 4; ++j)
                    if (j != k) c[k] *= (frac - j) / double(k - j);
            }
            const float* h = raw.get() + (s * 2 + ear) * taps;
            float* out = baked.get() + (s * 2 + ear) * length;
            for (std::uint32_t t = 0; t < taps; ++t)
                for (int k = 0; k < 4; ++k) {
                    const std::uint32_t at = t + std::uint32_t(base + k);
                    if (at < length) out[at] += float(c[k] * h[t]);
                }
            if (full > length) {  // truncated: fade the tail out rather than cut it
                const std::uint32_t fade = std::min<std::uint32_t>(32, length / 4);
                for (std::uint32_t i = 0; i < fade; ++i) out[length - fade + i] *= float(0.5 + 0.5 * std::cos(kPi * (i + 1) / double(fade + 1)));
            }
        }

    // Mid and side filters, scaled so a centred sound keeps its level where the HRTF is flat: the low hundreds of hertz, which
    // is also where the mono bass band joins it.
    std::fill(filters, filters + std::size_t(4) * maxTaps, 0.0f);
    for (int ear = 0; ear < 2; ++ear) {
        float* mid = filters + std::size_t(ear * 2 + 0) * maxTaps;
        float* side = filters + std::size_t(ear * 2 + 1) * maxTaps;
        const float* fromLeft = baked.get() + (0 * 2 + ear) * length;
        const float* fromRight = baked.get() + (1 * 2 + ear) * length;
        for (std::uint32_t t = 0; t < length; ++t) {
            mid[t] = fromLeft[t] + fromRight[t];
            side[t] = fromLeft[t] - fromRight[t];
        }
    }
    double level = 0;
    for (int ear = 0; ear < 2; ++ear)
        for (double hz : {150.0, 250.0, 350.0}) level += magnitudeAt(filters + std::size_t(ear * 2) * maxTaps, length, hz, rate) / 6.0;
    const float scale = level > 1e-6 ? float(1.0 / level) : 1.0f;
    for (std::size_t i = 0; i < std::size_t(4) * maxTaps; ++i) filters[i] *= scale;

    // A small room: each speaker's first reflections from the image sources of side walls, the wall behind and the ceiling. Each
    // reaches the ears with a broadband head shadow and the far ear's Woodworth delay, then one low-pass for the walls.
    static constexpr double kDelayMs[2][kReflections] = {{3.1, 5.3, 7.9, 11.3, 16.7, 23.9}, {3.4, 5.9, 8.6, 12.2, 17.9, 25.3}};
    static constexpr double kAzimuth[kReflections] = {-68, 62, -118, 128, -158, 172};  // the left speaker's; mirrored for the right
    static constexpr double kGain[kReflections] = {0.55, 0.47, 0.36, 0.30, 0.22, 0.16};
    double energy = 0;
    for (double g : kGain) energy += g * g;
    for (int s = 0; s < 2; ++s)
        for (std::uint32_t k = 0; k < kReflections; ++k) {
            const double azimuth = (s == 0 ? 1 : -1) * kAzimuth[k] * kPi / 180.0;
            const double lateral = std::sin(azimuth);  // +1 fully right
            const double theta = std::asin(std::min(1.0, std::fabs(lateral)));
            const double itd = kRoomHeadRadius / kSoundSpeed * (theta + std::sin(theta)) * rate;
            for (int ear = 0; ear < 2; ++ear) {
                const double facing = lateral * (ear == 0 ? -1 : 1);
                Reflection& r = design.reflections[s][k];
                r.gain[ear] = float(kGain[k] * (0.725 + 0.275 * facing));
                r.delay[ear] = std::uint32_t(std::lround(kDelayMs[s][k] * 1e-3 * rate + (facing < 0 ? itd : 0.0)));
            }
        }
    design.roomGain = float(p.room_mix * 0.7 / std::sqrt(energy));
    design.roomSmoothing = float(1.0 - std::exp(-2 * kPi * 4500.0 / rate));
}

}  // namespace

struct ms_virtualizer {
    struct Path {
        Design d{};
        float* filters{};  // [ear][mid, side][maxTaps]
        std::array<std::array<Biquad, 2>, 2> high{};   // per ear, Linkwitz-Riley high-pass on the virtual-speaker signal
        std::array<std::array<Biquad, 2>, 2> highNear{};  // the same for the near-speaker-only signal, run during the on/off fade
        std::array<Biquad, 2> low{};                   // Linkwitz-Riley low-pass on the mid signal
        double room[2]{};
        void setCrossover(double rate) noexcept {
            const double hz = d.params.bass_mono_hz;
            if (hz <= 0) return;
            for (auto& ear : high) for (Biquad& q : ear) q.set(hz, rate, true);
            for (auto& ear : highNear) for (Biquad& q : ear) q.set(hz, rate, true);
            for (Biquad& q : low) q.set(hz, rate, false);
        }
        void clear() noexcept {
            for (auto& ear : high) for (Biquad& q : ear) q.clear();
            for (auto& ear : highNear) for (Biquad& q : ear) q.clear();
            for (Biquad& q : low) q.clear();
            room[0] = room[1] = 0;
        }
        void flush() noexcept {
            for (auto& ear : high) for (Biquad& q : ear) q.flush();
            for (auto& ear : highNear) for (Biquad& q : ear) q.flush();
            for (Biquad& q : low) q.flush();
            for (double& r : room) if (std::fabs(r) < 1e-30) r = 0;
        }
    };

    double rate{};
    std::uint32_t maxTaps{}, history{};

    // Control side.
    mutable std::mutex control;
    HrtfSet* set{};
    ms_virtualizer_params params{};
    Design scratchDesign{};
    Aligned<float> scratch;

    // Handoff: an odd sequence means a write is under way.
    std::atomic<std::uint32_t> sequence{0};
    Design pendingDesign{};
    Aligned<float> pendingFilters;

    // Render side.
    std::uint32_t seen{0};
    Path paths[2]{};
    Path* current{&paths[0]};
    Path* previous{&paths[1]};
    Aligned<float> filterStore, mid, side;  // mid and side: [history + kChunk], the newest frame last
    float conv[4][kChunk]{};
    float wet[2][2][kChunk]{}, near[2][2][kChunk]{};  // [current, previous][ear][frame]
    std::uint32_t designFade{0}, designFadeFrames{1}, enableFadeFrames{1}, warm{0}, warmFrames{1};
    double enable{0}, powerSmoothing{};
    bool fading{false};
    // Per ear: powers of dry, near-only and full signals, and the dry-near and near-full cross products.
    double power[2][5]{};

    ~ms_virtualizer() {
        if (set) ms_hrtf_release(asHandle(set));
    }

    void publish() {
        buildDesign(*set, params, rate, maxTaps, scratchDesign, scratch.data());
        const std::uint32_t start = sequence.load(std::memory_order_relaxed);
        sequence.store(start + 1, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        pendingDesign = scratchDesign;
        std::memcpy(pendingFilters.data(), scratch.data(), sizeof(float) * 4 * maxTaps);
        sequence.store(start + 2, std::memory_order_release);
    }

    void accept() noexcept {
        if (designFade) return;  // one crossfade at a time; a newer design waits for the next block
        const std::uint32_t before = sequence.load(std::memory_order_acquire);
        if (before == seen || (before & 1u)) return;
        Path* next = previous;
        next->d = pendingDesign;
        std::memcpy(next->filters, pendingFilters.data(), sizeof(float) * 4 * maxTaps);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sequence.load(std::memory_order_relaxed) != before) return;  // torn: try again next block
        seen = before;
        next->high = current->high;
        next->highNear = current->highNear;
        next->low = current->low;
        next->room[0] = current->room[0];
        next->room[1] = current->room[1];
        next->setCrossover(rate);
        previous = current;
        current = next;
        designFade = enable > 0 ? designFadeFrames : 0;
    }

    // The full virtual-speaker signal into out, and with nearOut the near-speaker-only signal: each ear hearing just its own
    // speaker, doubled so a centred sound keeps its level. The on/off fade passes through that one, because it is in phase with
    // the dry input where the full signal, with the other speaker's delayed path, can be close to opposite phase.
    void render(Path& p, std::uint32_t n, float* const out[2], float* const nearOut[2]) noexcept {
        const std::uint32_t length = p.d.length;
        const float width = p.d.params.width;
        const float* m = mid.data();
        const float* s = side.data();
        const float* mFrom = m + history - (length - 1);
        const float* sFrom = s + history - (length - 1);
        for (int ear = 0; ear < 2; ++ear) {
            const float* fm = p.filters + std::size_t(ear * 2 + 0) * maxTaps + length - 1;
            const float* fs = p.filters + std::size_t(ear * 2 + 1) * maxTaps + length - 1;
            vDSP_conv(mFrom, 1, fm, -1, conv[0], 1, n, length);
            vDSP_conv(sFrom, 1, fs, -1, conv[1], 1, n, length);
            for (std::uint32_t i = 0; i < n; ++i) out[ear][i] = conv[0][i] + width * conv[1][i];
            if (nearOut) {
                // Near speaker only: ear = own * 2 B[own][ear] = M (FM +- FS) +- w S (FM +- FS), + for the left ear, - for the right.
                vDSP_conv(mFrom, 1, fs, -1, conv[2], 1, n, length);
                vDSP_conv(sFrom, 1, fm, -1, conv[3], 1, n, length);
                const float sign = ear == 0 ? 1.0f : -1.0f;
                for (std::uint32_t i = 0; i < n; ++i) nearOut[ear][i] = out[ear][i] + sign * (conv[2][i] + width * conv[3][i]);
            }
        }
        if (p.d.roomGain > 0.0f) {
            const double smoothing = p.d.roomSmoothing, gain = p.d.roomGain;
            for (std::uint32_t i = 0; i < n; ++i) {
                float sum[2] = {0.0f, 0.0f};
                for (int speaker = 0; speaker < 2; ++speaker) {
                    const float sign = speaker == 0 ? width : -width;
                    for (const Reflection& r : p.d.reflections[speaker])
                        for (int ear = 0; ear < 2; ++ear) {
                            const std::uint32_t at = history + i - r.delay[ear];
                            sum[ear] += r.gain[ear] * (m[at] + sign * s[at]);
                        }
                }
                for (int ear = 0; ear < 2; ++ear) {
                    p.room[ear] += smoothing * (sum[ear] - p.room[ear]);
                    out[ear][i] += float(gain * p.room[ear]);
                }
            }
        }
        if (p.d.params.bass_mono_hz > 0) {
            for (std::uint32_t i = 0; i < n; ++i) {
                const double low = p.low[1].run(p.low[0].run(m[history + i]));
                for (int ear = 0; ear < 2; ++ear) {
                    out[ear][i] = float(p.high[ear][1].run(p.high[ear][0].run(out[ear][i])) + low);
                    if (nearOut) nearOut[ear][i] = float(p.highNear[ear][1].run(p.highNear[ear][0].run(nearOut[ear][i])) + low);
                }
            }
        }
    }

    void process(float* left, float* right, std::uint32_t frames) noexcept {
        accept();
        const double step = 1.0 / enableFadeFrames;
        for (std::uint32_t offset = 0; offset < frames;) {
            const std::uint32_t n = std::min(kChunk, frames - offset);
            float* l = left + offset;
            float* r = right + offset;
            float* m = mid.data() + history;
            float* s = side.data() + history;
            for (std::uint32_t i = 0; i < n; ++i) {
                m[i] = 0.5f * (l[i] + r[i]);
                s[i] = 0.5f * (l[i] - r[i]);
            }
            const double target = current->d.params.enabled ? 1.0 : 0.0;
            if (enable > 0.0 || target > 0.0) {
                if (enable == 0.0 && !fading) {  // from the bypass: no stale state, and time for the crossover to settle unheard
                    current->clear();
                    warm = warmFrames;
                }
                const bool fade = enable != target;
                if (fade && !fading) {  // a fade starts: the near-only filters and the level trackers start fresh
                    for (Path& p : paths) for (auto& ear : p.highNear) for (Biquad& q : ear) q.clear();
                    std::memset(power, 0, sizeof power);
                }
                fading = fade;
                float* const curOut[2] = {wet[0][0], wet[0][1]};
                float* const curNear[2] = {near[0][0], near[0][1]};
                float* const prevOut[2] = {wet[1][0], wet[1][1]};
                float* const prevNear[2] = {near[1][0], near[1][1]};
                render(*current, n, curOut, fade ? curNear : nullptr);
                if (designFade) render(*previous, n, prevOut, fade ? prevNear : nullptr);
                for (std::uint32_t i = 0; i < n; ++i) {
                    float full[2] = {wet[0][0][i], wet[0][1][i]};
                    float nearOnly[2] = {near[0][0][i], near[0][1][i]};
                    if (designFade) {
                        const float t = 1.0f - float(designFade) / float(designFadeFrames);
                        for (int ear = 0; ear < 2; ++ear) {
                            full[ear] = t * full[ear] + (1.0f - t) * wet[1][ear][i];
                            nearOnly[ear] = t * nearOnly[ear] + (1.0f - t) * near[1][ear][i];
                        }
                        --designFade;
                    }
                    if (!fade) {
                        l[i] = full[0];
                        r[i] = full[1];
                        continue;
                    }
                    if (warm) --warm;
                    else enable = target > enable ? std::min(1.0, enable + step) : std::max(0.0, enable - step);
                    // Two stages: dry to near-only (equal-power gains), then near-only to full (linear gains, since the full signal
                    // contains the near one). A level correction from the tracked powers then puts the output on the straight line
                    // from the dry power to the full power, so neither a partial cancellation between the signals mixed nor the
                    // near-only signal's own level shows as a dip or a bump.
                    const bool first = enable <= 0.5;
                    const double u = first ? 2.0 * enable : 2.0 * enable - 1.0;
                    double a, b;
                    if (first) {
                        a = std::cos(0.5 * kPi * u);
                        b = std::sin(0.5 * kPi * u);
                    } else {
                        a = 1.0 - u;
                        b = u;
                    }
                    const bool settled = enable == 0.0 || enable == 1.0;
                    float* io[2] = {l, r};
                    for (int ear = 0; ear < 2; ++ear) {
                        const double dry = io[ear][i], x0 = nearOnly[ear], x1 = full[ear];
                        double* p = power[ear];
                        p[0] += powerSmoothing * (dry * dry - p[0]);
                        p[1] += powerSmoothing * (x0 * x0 - p[1]);
                        p[2] += powerSmoothing * (x1 * x1 - p[2]);
                        p[3] += powerSmoothing * (dry * x0 - p[3]);
                        p[4] += powerSmoothing * (x0 * x1 - p[4]);
                        if (settled) {  // exact ends: the dry input bit for bit, or the full signal
                            io[ear][i] = enable == 0.0 ? io[ear][i] : full[ear];
                            continue;
                        }
                        const double from = first ? dry : x0, to = first ? x0 : x1;
                        const double pFrom = first ? p[0] : p[1], pTo = first ? p[1] : p[2], cross = first ? p[3] : p[4];
                        const double wanted = (1.0 - enable) * p[0] + enable * p[2];
                        const double got = a * a * pFrom + b * b * pTo + 2 * a * b * cross;
                        const double k = got <= 1e-14 || wanted <= 1e-14 ? 1.0 : std::clamp(std::sqrt(wanted / got), 0.125, 8.0);
                        io[ear][i] = float(k * (a * from + b * to));
                    }
                }
                current->flush();
                previous->flush();
                for (auto& p : power) for (double& v : p) if (std::fabs(v) < 1e-30) v = 0;
            } else {
                designFade = 0;
                fading = false;
            }
            std::memmove(mid.data(), mid.data() + n, sizeof(float) * history);
            std::memmove(side.data(), side.data() + n, sizeof(float) * history);
            offset += n;
        }
    }

    void reset() noexcept {
        std::fill(mid.data(), mid.data() + history + kChunk, 0.0f);
        std::fill(side.data(), side.data() + history + kChunk, 0.0f);
        paths[0].clear();
        paths[1].clear();
        std::memset(power, 0, sizeof power);
        designFade = 0;
        warm = 0;
        fading = false;
        enable = current->d.params.enabled ? 1.0 : 0.0;
    }
};

extern "C" {

void ms_virtualizer_params_default(ms_virtualizer_params* p) {
    if (!p) return;
    p->angle_degrees = 30.0f;
    p->room_mix = 0.25f;
    p->width = 1.0f;
    p->bass_mono_hz = 120.0f;
    p->enabled = 1;
}

void ms_virtualizer_desc_default(ms_virtualizer_desc* d) {
    if (!d) return;
    d->sample_rate = 48000.0f;
    d->max_filter_taps = 512;
    d->hrtf = nullptr;
    ms_virtualizer_params_default(&d->params);
}

ms_status ms_virtualizer_create(const ms_virtualizer_desc* desc, ms_virtualizer** out) {
    if (!desc || !out) return MS_ERR_INVALID_ARGUMENT;
    *out = nullptr;
    if (!(desc->sample_rate >= 8000.0f && desc->sample_rate <= 192000.0f)) return MS_ERR_INVALID_ARGUMENT;
    try {
        std::unique_ptr<ms_virtualizer> v(new ms_virtualizer);
        v->rate = desc->sample_rate;
        v->maxTaps = std::clamp<std::uint32_t>(desc->max_filter_taps ? desc->max_filter_taps : 512, 64, 4096);
        v->history = std::max(v->maxTaps, std::uint32_t(std::ceil(kRoomMaxSeconds * v->rate)) + 1);
        if (desc->hrtf) {
            HrtfSet* given = asSet(desc->hrtf);
            if (given->sampleRate != float(v->rate)) {
                v->set = mspatial::hrtf::resampleSet(*given, float(v->rate)).release();
            } else {
                ms_hrtf_retain(desc->hrtf);
                v->set = given;
            }
        } else {
            v->set = mspatial::hrtf::buildSphereSet(0.0875f, float(v->rate)).release();
        }
        if (!v->set) return MS_ERR_OUT_OF_MEMORY;
        v->params = sanitised(desc->params, v->rate);
        v->scratch.reset(std::size_t(4) * v->maxTaps);
        v->pendingFilters.reset(std::size_t(4) * v->maxTaps);
        v->filterStore.reset(std::size_t(8) * v->maxTaps);
        v->mid.reset(v->history + kChunk);
        v->side.reset(v->history + kChunk);
        v->paths[0].filters = v->filterStore.data();
        v->paths[1].filters = v->filterStore.data() + std::size_t(4) * v->maxTaps;
        buildDesign(*v->set, v->params, v->rate, v->maxTaps, v->paths[0].d, v->paths[0].filters);
        v->paths[0].setCrossover(v->rate);
        v->designFadeFrames = std::max<std::uint32_t>(1, std::uint32_t(kDesignFadeSeconds * v->rate));
        v->enableFadeFrames = std::max<std::uint32_t>(1, std::uint32_t(kEnableFadeSeconds * v->rate));
        v->powerSmoothing = 1.0 - std::exp(-1.0 / (kPowerSeconds * v->rate));
        v->warmFrames = std::max<std::uint32_t>(1, std::uint32_t(kWarmSeconds * v->rate));
        v->enable = v->params.enabled ? 1.0 : 0.0;
        *out = v.release();
        return MS_OK;
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
}

ms_status ms_virtualizer_set_params(ms_virtualizer* v, const ms_virtualizer_params* params) {
    if (!v || !params) return MS_ERR_INVALID_ARGUMENT;
    try {
        std::lock_guard<std::mutex> lock(v->control);
        v->params = sanitised(*params, v->rate);
        v->publish();
        return MS_OK;
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
}

void ms_virtualizer_get_params(const ms_virtualizer* v, ms_virtualizer_params* params) {
    if (!v || !params) return;
    std::lock_guard<std::mutex> lock(v->control);
    *params = v->params;
}

ms_status ms_virtualizer_set_hrtf(ms_virtualizer* v, ms_hrtf* hrtf) {
    if (!v) return MS_ERR_INVALID_ARGUMENT;
    try {
        HrtfSet* next = nullptr;
        if (!hrtf) {
            next = mspatial::hrtf::buildSphereSet(0.0875f, float(v->rate)).release();
        } else if (asSet(hrtf)->sampleRate != float(v->rate)) {
            next = mspatial::hrtf::resampleSet(*asSet(hrtf), float(v->rate)).release();
        } else {
            ms_hrtf_retain(hrtf);
            next = asSet(hrtf);
        }
        if (!next) return MS_ERR_OUT_OF_MEMORY;
        std::lock_guard<std::mutex> lock(v->control);
        // The render side holds only copied filters, never the set, so the old one can go now.
        HrtfSet* old = v->set;
        v->set = next;
        if (old) ms_hrtf_release(asHandle(old));
        v->publish();
        return MS_OK;
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
}

ms_status ms_virtualizer_process(ms_virtualizer* v, float* const* io, uint32_t frames) {
    if (!v || !io || !io[0] || !io[1]) return MS_ERR_INVALID_ARGUMENT;
    v->process(io[0], io[1], frames);
    return MS_OK;
}

uint32_t ms_virtualizer_latency_frames(const ms_virtualizer* v) { return v ? 1u : 0u; }

void ms_virtualizer_reset(ms_virtualizer* v) {
    if (v) v->reset();
}

void ms_virtualizer_release(ms_virtualizer* v) { delete v; }

}  // extern "C"
