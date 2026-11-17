// SPDX-License-Identifier: Apache-2.0
// The room floor: an eight-line feedback delay network with a Householder matrix, optional early reflections and an HRTF-matched
// interaural coherence; and room matching (presets, a head-tracking rule, and a fit from a measured impulse response). See
// marathon_spatial_room.h.
#include "marathon_spatial/marathon_spatial_room.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <new>
#include <vector>

namespace {

constexpr int kLines = 8;
// Mutually prime lengths in ms, spread so modes fill in: a furnished room's mean free path is a few metres.
constexpr double kLineMs[kLines] = {11.3, 13.7, 17.1, 19.9, 23.3, 27.1, 31.3, 36.7};
constexpr double kMaxSize = 2.5;
// Each ear reads every line with its own signs, so the ears are decorrelated; the signs are orthogonal rows.
constexpr float kLeft[kLines] = {1, -1, 1, -1, 1, -1, 1, -1};
constexpr float kRight[kLines] = {1, 1, -1, -1, 1, 1, -1, -1};
constexpr int kMaxEarly = 16;
constexpr int kBands = MS_ROOM_COHERENCE_BANDS;
constexpr double kCrossovers[kBands - 1] = {200.0, 400.0, 800.0, 1600.0, 3200.0};  // as the acoustics' late tail
constexpr double kPreSeconds = 0.1;  // pre-delay plus the latest early reflection, with room to spare

float clampf(float v, float lo, float hi, float d) { return std::clamp(std::isfinite(v) ? v : d, lo, hi); }

ms_room_floor_params sanitised(ms_room_floor_params p) {
    ms_room_floor_params d;
    ms_room_floor_params_default(&d);
    p.level_db = clampf(p.level_db, -40.0f, 10.0f, d.level_db);
    p.rt60_seconds = clampf(p.rt60_seconds, 0.1f, 1.5f, d.rt60_seconds);
    p.high_damping = clampf(p.high_damping, 1.0f, 4.0f, d.high_damping);
    p.predelay_ms = clampf(p.predelay_ms, 0.0f, 40.0f, d.predelay_ms);
    p.low_cut_hz = clampf(p.low_cut_hz, 20.0f, 400.0f, d.low_cut_hz);
    p.early_density = clampf(p.early_density, 0.0f, 1.0f, 0.0f);
    p.size_scale = std::isfinite(p.size_scale) && p.size_scale > 0.0f ? std::clamp(p.size_scale, 0.5f, float(kMaxSize)) : 1.0f;
    p.mid_band_rt60 = p.mid_band_rt60 != 0 ? 1 : 0;
    return p;
}

int earlyCount(const ms_room_floor_params& p) {
    // An even count: the taps come in mirrored pairs.
    return p.early_density > 0.0f ? std::clamp(2 * int(std::lround(2.0f + 6.0f * p.early_density)), 4, kMaxEarly) : 0;
}

struct Biquad {
    float b0, b1, b2, a1, a2;
};
struct Section {
    float z1{}, z2{};
};
float run(const Biquad& q, Section& s, float x) {
    const float y = q.b0 * x + s.z1;
    s.z1 = q.b1 * x - q.a1 * y + s.z2;
    s.z2 = q.b2 * x - q.a2 * y;
    return y;
}
// Butterworth sections, Q = 1/sqrt 2; two in a row make a Linkwitz-Riley split.
Biquad lowPass(double hz, double rate) {
    const double w = 2.0 * M_PI * hz / rate, cw = std::cos(w), alpha = std::sin(w) / (2.0 * 0.70710678118654752), a0 = 1.0 + alpha;
    return {float((1 - cw) / 2 / a0), float((1 - cw) / a0), float((1 - cw) / 2 / a0), float(-2 * cw / a0), float((1 - alpha) / a0)};
}
Biquad highPass(double hz, double rate) {
    const double w = 2.0 * M_PI * hz / rate, cw = std::cos(w), alpha = std::sin(w) / (2.0 * 0.70710678118654752), a0 = 1.0 + alpha;
    return {float((1 + cw) / 2 / a0), float(-(1 + cw) / a0), float((1 + cw) / 2 / a0), float(-2 * cw / a0), float((1 - alpha) / a0)};
}

// |H| of the one-pole y = (1 - a) x + a y at w.
double onePole(double a, double w) { return (1 - a) / std::sqrt(1 - 2 * a * std::cos(w) + a * a); }

}  // namespace

extern "C" const float ms_room_coherence_hz[MS_ROOM_COHERENCE_BANDS] = {141.4f, 282.8f, 565.7f, 1131.4f, 2262.7f, 4525.5f};

struct ms_room_floor;
namespace {
struct Calibration {
    float calibration{1.0f}, earlyScale{0.0f};
};
struct Coherence {
    bool on{false};
    std::array<float, kBands> c{};
};
Calibration measureCalibration(double rate, const ms_room_floor_params& p, const Coherence& coherence);
}  // namespace

struct ms_room_floor {
    double rate;
    std::atomic<std::uint32_t> sequence{0};
    ms_room_floor_params pending{};
    float pendingCalibration{1.0f}, pendingEarly{0.0f};
    Coherence pendingCoherence{};
    std::uint32_t seen{0};
    // The control thread's own copies, so set_params and set_coherence each recalibrate with the other's latest.
    ms_room_floor_params control{};
    Coherence controlCoherence{};

    ms_room_floor_params p{};
    Coherence coherence{};
    std::array<std::vector<float>, kLines> line;
    std::array<std::uint32_t, kLines> length{}, at{};
    std::array<float, kLines> gain{}, damp{}, state{};
    std::vector<float> pre;
    std::uint32_t preLength{}, preAt{};
    float wet{}, hpCoeff{}, hpIn{}, hpOut{};
    // Coherence: the ears' difference is high-passed at 500 Hz, so below it both ears hear the same tail.
    float sideCoeff{}, sideIn{}, sideOut{}, side2In{}, side2Out{};
    float calibration{1.0f};  // makes the tail's energy level_db under a dry impulse; measured on the control thread
    // Early reflections: taps on the pre-delay line, each ear its own delay and gain.
    int early{0};
    float earlyScale{0.0f};
    std::array<std::uint32_t, kMaxEarly> earlyDelay[2]{};
    std::array<float, kMaxEarly> earlyGain[2]{};
    // The HRTF-matched coherence: both ears split into six bands; per band a share of the common and the different signal.
    std::array<Biquad, kBands - 1> splitLow{}, splitHigh{};
    std::array<std::array<std::array<Section, 4>, kBands - 1>, 2> split{};
    std::array<float, kBands> common{}, apart{};
    // For the calibration probe only.
    bool lateOff{false}, earlyOff{false};

    ms_room_floor(double r, const ms_room_floor_params& params) : rate(r) {
        for (int i = 0; i < kLines; ++i) line[i].assign(std::size_t(kLineMs[i] * kMaxSize * 1e-3 * rate) + 2, 0.0f);
        pre.assign(std::size_t(kPreSeconds * rate) + 2, 0.0f);
        p = pending = control = sanitised(params);
        for (int k = 0; k + 1 < kBands; ++k) {
            splitLow[k] = lowPass(kCrossovers[k], rate);
            splitHigh[k] = highPass(kCrossovers[k], rate);
        }
        design();
    }
    ms_room_floor(double r, const ms_room_floor_params& params, Calibration cal, const Coherence& coh) : ms_room_floor(r, params) {
        calibration = pendingCalibration = cal.calibration;
        earlyScale = pendingEarly = cal.earlyScale;
        coherence = pendingCoherence = controlCoherence = coh;
        design();
    }
    void design() {
        wet = p.level_db <= -39.0f ? 0.0f : calibration * std::pow(10.0f, p.level_db / 20.0f);
        for (int i = 0; i < kLines; ++i) {
            length[i] = std::max<std::uint32_t>(2, std::uint32_t(kLineMs[i] * double(p.size_scale) * 1e-3 * rate));
            if (at[i] >= length[i]) at[i] = 0;
        }
        // Feedback gain per line for the mid-band RT60, and a one-pole low-pass whose extra loss gives the top a decay
        // high_damping times faster (judged at 5 kHz).
        const double w = 2.0 * M_PI * 5000.0 / rate;
        if (!p.mid_band_rt60) {
            for (int i = 0; i < kLines; ++i) {
                const double seconds = double(length[i]) / rate;
                gain[i] = float(std::pow(10.0, -3.0 * seconds / p.rt60_seconds));
                const double topGain = std::pow(10.0, -3.0 * seconds * p.high_damping / p.rt60_seconds) / gain[i];  // wanted |H(5 kHz)|
                // |H| of y = (1 - a) x + a y at w: (1 - a) / sqrt(1 - 2a cos w + a^2). Solve for a by bisection.
                double lo = 0.0, hi = 0.999;
                for (int it = 0; it < 40; ++it) {
                    const double a = 0.5 * (lo + hi), h = (1 - a) / std::sqrt(1 - 2 * a * std::cos(w) + a * a);
                    (h > topGain ? lo : hi) = a;
                }
                damp[i] = float(0.5 * (lo + hi));
            }
        } else {
            // Matched: the loop's loss at the mid band (geometric mean of 500 Hz and 1 kHz, where T30 is read) is exactly the RT60's,
            // and at 5 kHz high_damping times it. The bass may ring longer, up to 1.5 times, as rooms do.
            const double w500 = 2.0 * M_PI * 500.0 / rate, w1k = 2.0 * M_PI * 1000.0 / rate;
            const auto mid = [&](double a) { return std::sqrt(onePole(a, w500) * onePole(a, w1k)); };
            for (int i = 0; i < kLines; ++i) {
                const double seconds = double(length[i]) / rate;
                const double tMid = std::pow(10.0, -3.0 * seconds / p.rt60_seconds);
                const double ratio = std::pow(10.0, -3.0 * seconds * (p.high_damping - 1.0) / p.rt60_seconds);  // |H(5k)| / |H(mid)|
                double lo = 0.0, hi = 0.9999;
                for (int it = 0; it < 50; ++it) {
                    const double a = 0.5 * (lo + hi);
                    (onePole(a, w) / mid(a) > ratio ? lo : hi) = a;
                }
                const double a = 0.5 * (lo + hi);
                damp[i] = float(a);
                gain[i] = float(std::min(tMid / mid(a), std::pow(tMid, 1.0 / 1.5)));
            }
        }
        preLength = std::uint32_t(p.predelay_ms * 1e-3 * rate) + 1;
        hpCoeff = float(std::exp(-2.0 * M_PI * p.low_cut_hz / rate));
        sideCoeff = float(std::exp(-2.0 * M_PI * 500.0 / rate));
        designEarly();
        for (int k = 0; k < kBands; ++k) {
            const float c = std::clamp(coherence.c[k], -1.0f, 1.0f);
            common[k] = std::sqrt(0.5f * (1.0f + c));
            apart[k] = std::sqrt(0.5f * (1.0f - c));
        }
    }
    // Early reflections from the first floor bounce (about 3.5 ms in a furnished room) to just after the tail begins, denser as they go
    // (as image sources multiply), on the room's decay envelope, from both sides in mirrored pairs so the ears carry equal energy;
    // each with a spherical-head interaural delay and a gentle level difference.
    void designEarly() {
        early = earlyCount(p);
        const double s = p.size_scale;
        const double t0 = 3.5e-3 * std::sqrt(s), t1 = std::max(t0 + 4e-3, p.predelay_ms * 1e-3 + kLineMs[0] * s * 1e-3 + 4e-3);
        const std::uint32_t most = std::uint32_t(pre.size()) - 1;
        for (int k = 0; k < early; ++k) {
            const int pair = k / 2;
            const double side = (k & 1) ? -1.0 : 1.0;  // +1 left
            const double u = (double(pair) + 0.5 + 0.35 * (std::fmod(pair * 0.6180339887, 1.0) - 0.5)) / double((early + 1) / 2);
            const double t = t0 + (t1 - t0) * std::sqrt(std::clamp(u, 0.0, 1.0)) + (k & 1) * 0.37e-3;
            const double az = (20.0 + 140.0 * std::fmod(pair * 0.3819660113 + 0.21, 1.0)) * M_PI / 180.0;
            const double lateral = side * std::sin(az), itd = 0.00066 * lateral;
            const double sign = ((pair * 7 + k) % 3 == 1) ? -1.0 : 1.0;
            const double amp = sign * std::pow(10.0, -3.0 * t / p.rt60_seconds);
            const double gl = std::sqrt(0.5 * (1.0 + 0.5 * lateral)), gr = std::sqrt(0.5 * (1.0 - 0.5 * lateral));
            earlyDelay[0][k] = std::clamp<std::uint32_t>(std::uint32_t(std::lround((t - 0.5 * itd) * rate)), 1, most);
            earlyDelay[1][k] = std::clamp<std::uint32_t>(std::uint32_t(std::lround((t + 0.5 * itd) * rate)), 1, most);
            earlyGain[0][k] = float(amp * gl);
            earlyGain[1][k] = float(amp * gr);
        }
    }
    void reset() {
        for (auto& l : line) std::fill(l.begin(), l.end(), 0.0f);
        std::fill(pre.begin(), pre.end(), 0.0f);
        state.fill(0.0f);
        at.fill(0);
        preAt = 0;
        hpIn = hpOut = sideIn = sideOut = side2In = side2Out = 0.0f;
        split = {};
    }
    float bands(int ear, float x, const std::array<float, kBands>& g) {
        float rest = x, sum = 0.0f;
        for (int k = 0; k + 1 < kBands; ++k) {
            auto& st = split[ear][k];
            const float low = run(splitLow[k], st[1], run(splitLow[k], st[0], rest));
            rest = run(splitHigh[k], st[3], run(splitHigh[k], st[2], rest));
            sum += g[k] * low;
        }
        return sum + g[kBands - 1] * rest;
    }
    void process(float* left, float* right, std::uint32_t frames) {
        const std::uint32_t before = sequence.load(std::memory_order_acquire);
        if (before != seen && (before & 1u) == 0) {
            const ms_room_floor_params copy = pending;
            const float cal = pendingCalibration, earlyCal = pendingEarly;
            const Coherence coh = pendingCoherence;
            if (sequence.load(std::memory_order_acquire) == before) {
                p = copy;
                calibration = cal;
                earlyScale = earlyCal;
                coherence = coh;
                seen = before;
                design();
            }
        }
        if (wet == 0.0f) return;
        const float norm = 1.0f / std::sqrt(float(kLines));
        const std::uint32_t preSize = std::uint32_t(pre.size());
        const bool late = !lateOff, reflections = early > 0 && !earlyOff;
        for (std::uint32_t n = 0; n < frames; ++n) {
            // Mono in, high-passed, delayed.
            const float x = 0.5f * (left[n] + right[n]);
            hpOut = hpCoeff * (hpOut + x - hpIn);
            hpIn = x;
            pre[preAt] = hpOut;
            const std::uint32_t read = (preAt + preSize - preLength) % preSize;
            const float input = pre[read];
            float el = 0.0f, er = 0.0f;
            if (reflections)
                for (int k = 0; k < early; ++k) {
                    el += earlyGain[0][k] * pre[(preAt + preSize - earlyDelay[0][k]) % preSize];
                    er += earlyGain[1][k] * pre[(preAt + preSize - earlyDelay[1][k]) % preSize];
                }
            preAt = (preAt + 1) % preSize;
            if (late) {
                // Read every line, damp it, mix by Householder (I - 2/N 11^T), write back with the input.
                std::array<float, kLines> out;
                float sum = 0.0f;
                for (int i = 0; i < kLines; ++i) {
                    const float y = line[i][at[i]];
                    state[i] = (1.0f - damp[i]) * y + damp[i] * state[i];
                    out[i] = state[i] * gain[i];
                    sum += out[i];
                }
                float l = 0.0f, r = 0.0f;
                const float back = 2.0f / float(kLines) * sum;
                for (int i = 0; i < kLines; ++i) {
                    line[i][at[i]] = out[i] - back + input * norm;
                    at[i] = at[i] + 1 == length[i] ? 0 : at[i] + 1;
                    l += kLeft[i] * out[i];
                    r += kRight[i] * out[i];
                }
                if (!coherence.on) {
                    // Mid stays; the side keeps only what is above 500 Hz.
                    const float mid = 0.5f * (l + r), side = 0.5f * (l - r);
                    sideOut = sideCoeff * (sideOut + side - sideIn);
                    sideIn = side;
                    side2Out = sideCoeff * (side2Out + sideOut - side2In);  // two poles: the bass is held together
                    side2In = sideOut;
                    left[n] += wet * norm * (mid + side2Out);
                    right[n] += wet * norm * (mid - side2Out);
                } else {
                    // l and r are uncorrelated with equal power; per band, sqrt((1+c)/2) of one plus and minus sqrt((1-c)/2) of the
                    // other correlates the ears by c at unchanged power.
                    const float a = bands(0, l, common), b = bands(1, r, apart);
                    left[n] += wet * norm * (a + b);
                    right[n] += wet * norm * (a - b);
                }
            }
            if (reflections) {
                left[n] += wet * earlyScale * el;
                right[n] += wet * earlyScale * er;
            }
        }
        for (float& s : state)
            if (std::fabs(s) < 1e-30f) s = 0.0f;
    }
};

namespace {
// The energy, both ears averaged, of the floor's output for a unit impulse at 0 dB.
double probeEnergy(double rate, const ms_room_floor_params& params, const Coherence& coh, bool lateOff, bool earlyOff, double seconds) {
    ms_room_floor_params p = params;
    p.level_db = 0.0f;
    ms_room_floor probe(rate, p);
    probe.coherence = coh;
    probe.earlyScale = 1.0f;
    probe.lateOff = lateOff;
    probe.earlyOff = earlyOff;
    probe.design();
    const std::uint32_t n = std::uint32_t(rate * seconds);
    std::vector<float> l(n, 0.0f), r(n, 0.0f);
    l[0] = r[0] = 1.0f;
    for (std::uint32_t at = 0; at < n; at += 1024) probe.process(l.data() + at, r.data() + at, std::min<std::uint32_t>(1024, n - at));
    l[0] -= 1.0f;
    r[0] -= 1.0f;
    double e = 0.0;
    for (std::uint32_t i = 0; i < n; ++i) e += 0.5 * (double(l[i]) * l[i] + double(r[i]) * r[i]);
    return e;
}

// The tail's energy for a unit impulse at 0 dB, measured once per setting, so level_db means what it says whatever the decay. With early
// reflections, they take 0.5 * early_density of the late tail's energy, and the two together make level_db.
Calibration measureCalibration(double rate, const ms_room_floor_params& params, const Coherence& coherence) {
    const ms_room_floor_params p = sanitised(params);
    const double seconds = p.mid_band_rt60 ? std::min(4.5, 3.75 * p.rt60_seconds + 0.2) : std::min(3.0, 2.5 * p.rt60_seconds + 0.1);
    const double e = probeEnergy(rate, p, coherence, false, true, seconds);
    Calibration c;
    if (earlyCount(p) == 0) {
        c.calibration = e > 1e-20 ? float(1.0 / std::sqrt(e)) : 1.0f;
        return c;
    }
    const double share = 0.5 * p.early_density;
    const double e2 = probeEnergy(rate, p, coherence, true, false, kPreSeconds);
    c.earlyScale = e2 > 1e-20 && e > 1e-20 ? float(std::sqrt(share * e / e2)) : 0.0f;
    c.calibration = e > 1e-20 ? float(1.0 / std::sqrt(e * (1.0 + share))) : 1.0f;
    return c;
}

ms_status publish(ms_room_floor* room) {
    Calibration cal;
    try {
        cal = measureCalibration(room->rate, room->control, room->controlCoherence);
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
    const std::uint32_t start = room->sequence.load(std::memory_order_relaxed);
    room->sequence.store(start + 1, std::memory_order_release);
    room->pending = room->control;
    room->pendingCalibration = cal.calibration;
    room->pendingEarly = cal.earlyScale;
    room->pendingCoherence = room->controlCoherence;
    room->sequence.store(start + 2, std::memory_order_release);
    return MS_OK;
}

// ---- Impulse-response analysis ----

struct Decay {
    double edt{0}, t20{0}, t30{0};
};

// Schroeder backward integration of an energy sequence that starts at the direct sound, with the noise after the decay estimated
// from the last tenth: integration stops where the 10 ms envelope first comes within 5 dB of the noise, and the noise power is
// subtracted inside (Chu). Then least-squares lines through the ISO 3382-1 ranges.
Decay decayOf(const std::vector<double>& energy, double rate) {
    Decay d;
    const std::size_t n = energy.size();
    if (n < 16) return d;
    double noise = 0.0;
    const std::size_t tail = std::max<std::size_t>(1, n / 10);
    for (std::size_t i = n - tail; i < n; ++i) noise += energy[i];
    noise /= double(tail);
    const std::size_t block = std::max<std::size_t>(1, std::size_t(0.01 * rate));
    std::size_t limit = n, loudest = 0;
    double loudestPower = -1.0;
    std::vector<double> env;
    for (std::size_t b = 0; b * block < n; ++b) {
        double s = 0.0;
        const std::size_t end = std::min(n, (b + 1) * block);
        for (std::size_t i = b * block; i < end; ++i) s += energy[i];
        env.push_back(s / double(end - b * block));
        if (env.back() > loudestPower) loudestPower = env.back(), loudest = b;
    }
    for (std::size_t b = loudest; b < env.size(); ++b)
        if (env[b] < noise * 3.1623) {  // +5 dB
            limit = std::max<std::size_t>(block, b * block);
            break;
        }
    if (limit >= n - tail) noise = std::min(noise, 0.0);  // the decay never met a floor: there was no noise to remove
    std::vector<double> edc(limit);
    double acc = 0.0;
    for (std::size_t i = limit; i-- > 0;) {
        acc += energy[i] - noise;
        edc[i] = std::max(acc, 0.0);
    }
    if (!(edc[0] > 0.0)) return d;
    const auto line = [&](double hi, double lo) {
        // From where the curve first falls to hi dB to where it last stays above lo dB.
        const double h = edc[0] * std::pow(10.0, hi / 10.0), l = edc[0] * std::pow(10.0, lo / 10.0);
        std::size_t a = 0;
        while (a < limit && edc[a] > h) ++a;
        std::size_t b = a;
        while (b < limit && edc[b] >= l) ++b;
        if (b >= limit || b < a + 4) return 0.0;  // the range is not covered
        double st = 0, sy = 0, stt = 0, sty = 0;
        const double m = double(b - a);
        for (std::size_t i = a; i < b; ++i) {
            const double t = double(i) / rate, y = 10.0 * std::log10(edc[i] / edc[0]);
            st += t, sy += y, stt += t * t, sty += t * y;
        }
        const double slope = (m * sty - st * sy) / (m * stt - st * st);
        return slope < 0.0 ? -60.0 / slope : 0.0;
    };
    d.edt = line(0.0, -10.0);
    d.t20 = line(-5.0, -25.0);
    d.t30 = line(-5.0, -35.0);
    return d;
}

// One octave band's energy from the peak on: two Butterworth high-passes at f / sqrt 2 and two low-passes at f sqrt 2.
Decay bandDecay(const float* ir, std::size_t frames, std::size_t peak, double rate, double centre) {
    const Biquad hp = highPass(centre / std::sqrt(2.0), rate), lp = lowPass(centre * std::sqrt(2.0), rate);
    Section s[4];
    std::vector<double> e;
    e.reserve(frames - peak);
    for (std::size_t i = 0; i < frames; ++i) {
        const float y = run(lp, s[3], run(lp, s[2], run(hp, s[1], run(hp, s[0], ir[i]))));
        if (i >= peak) e.push_back(double(y) * y);
    }
    return decayOf(e, rate);
}

double best(const Decay& d) { return d.t30 > 0.0 ? d.t30 : d.t20; }

}  // namespace

extern "C" {

void ms_room_floor_params_default(ms_room_floor_params* p) {
    if (!p) return;
    p->level_db = -18.0f;
    p->rt60_seconds = 0.35f;
    p->high_damping = 2.0f;
    p->predelay_ms = 8.0f;
    p->low_cut_hz = 150.0f;
    p->early_density = 0.0f;
    p->size_scale = 1.0f;
    p->mid_band_rt60 = 0;
}

ms_status ms_room_floor_create(float rate, const ms_room_floor_params* params, ms_room_floor** room) {
    if (!room) return MS_ERR_INVALID_ARGUMENT;
    *room = nullptr;
    if (!(rate >= 8000.0f && rate <= 384000.0f)) return MS_ERR_INVALID_ARGUMENT;
    ms_room_floor_params chosen;
    if (params) chosen = *params;
    else ms_room_floor_params_default(&chosen);
    try {
        const Coherence none;
        *room = new ms_room_floor(rate, chosen, measureCalibration(rate, chosen, none), none);
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
    return MS_OK;
}

void ms_room_floor_destroy(ms_room_floor* room) { delete room; }

ms_status ms_room_floor_set_params(ms_room_floor* room, const ms_room_floor_params* params) {
    if (!room || !params) return MS_ERR_INVALID_ARGUMENT;
    const ms_room_floor_params previous = room->control;
    room->control = sanitised(*params);
    const ms_status s = publish(room);
    if (s != MS_OK) room->control = previous;
    return s;
}

ms_status ms_room_floor_set_coherence(ms_room_floor* room, const float* coherence) {
    if (!room) return MS_ERR_INVALID_ARGUMENT;
    const Coherence previous = room->controlCoherence;
    Coherence c;
    if (coherence) {
        c.on = true;
        for (int k = 0; k < kBands; ++k) c.c[k] = std::isfinite(coherence[k]) ? std::clamp(coherence[k], -1.0f, 1.0f) : 0.0f;
    }
    room->controlCoherence = c;
    const ms_status s = publish(room);
    if (s != MS_OK) room->controlCoherence = previous;
    return s;
}

void ms_room_floor_process(void* room, float* left, float* right, uint32_t frames, uint64_t) {
    if (room && left && right) static_cast<ms_room_floor*>(room)->process(left, right, frames);
}

void ms_room_floor_reset(ms_room_floor* room) {
    if (room) room->reset();
}

ms_status ms_room_descriptor_preset(ms_room_preset preset, ms_room_descriptor* room) {
    if (!room) return MS_ERR_INVALID_ARGUMENT;
    // Typical values, mid-band RT60 and DRR at about 1.5 m: a treated control room (EBU Tech 3276's 0.2 to 0.4 s), domestic rooms
    // around 0.4 to 0.6 s, a furnished office about 0.6 s, a large hall-like room about 1 s.
    switch (preset) {
        case MS_ROOM_PRESET_TREATED_STUDIO: *room = {0.25f, 8.0f, 0.3f, 0.85f, 30.0f}; return MS_OK;
        case MS_ROOM_PRESET_LIVING_ROOM: *room = {0.5f, 1.0f, 0.7f, 0.6f, 60.0f}; return MS_OK;
        case MS_ROOM_PRESET_BEDROOM: *room = {0.4f, 3.0f, 0.6f, 0.5f, 35.0f}; return MS_OK;
        case MS_ROOM_PRESET_OFFICE: *room = {0.6f, 0.0f, 0.85f, 0.75f, 90.0f}; return MS_OK;
        case MS_ROOM_PRESET_LARGE_ROOM: *room = {1.0f, -3.0f, 0.5f, 0.6f, 300.0f}; return MS_OK;
        default: return MS_ERR_INVALID_ARGUMENT;
    }
}

ms_status ms_room_floor_params_from_room(const ms_room_descriptor* room, int head_tracked, ms_room_floor_params* params) {
    if (!room || !params) return MS_ERR_INVALID_ARGUMENT;
    ms_room_floor_params p;
    ms_room_floor_params_default(&p);
    const float rt60 = clampf(room->rt60_seconds, 0.2f, 1.2f, 0.5f);
    float drr = clampf(room->drr_db, -6.0f, 20.0f, 1.0f);
    drr = head_tracked ? std::min(drr + MS_ROOM_HEAD_TRACKED_DRR_OFFSET_DB, MS_ROOM_TRACKED_DRR_CEILING_DB)
                       : std::min(drr, MS_ROOM_UNTRACKED_DRR_CEILING_DB);
    const float volume = clampf(room->volume_m3, 10.0f, 600.0f, 60.0f);
    const float size = std::clamp(std::cbrt(volume / 60.0f), 0.5f, float(kMaxSize));
    p.level_db = std::clamp(-drr, -39.0f, 10.0f);
    p.rt60_seconds = rt60;
    p.high_damping = 1.0f / clampf(room->brightness, 0.25f, 1.0f, 0.6f);
    p.predelay_ms = 4.0f + 3.0f * size;
    p.early_density = clampf(room->early_density, 0.0f, 1.0f, 0.6f);
    p.size_scale = size;
    p.mid_band_rt60 = 1;
    *params = p;
    return MS_OK;
}

ms_status ms_room_floor_fit_from_ir(const float* ir, uint32_t frames, float rate, ms_room_ir_analysis* analysis, ms_room_descriptor* room) {
    if (!ir || !(rate >= 16000.0f && rate <= 384000.0f) || double(frames) < 0.3 * rate) return MS_ERR_INVALID_ARGUMENT;
    try {
        std::size_t peak = 0;
        float most = 0.0f;
        for (std::size_t i = 0; i < frames; ++i) {
            if (!std::isfinite(ir[i])) return MS_ERR_INVALID_ARGUMENT;
            if (std::fabs(ir[i]) > most) most = std::fabs(ir[i]), peak = i;
        }
        if (!(most > 0.0f)) return MS_ERR_INVALID_ARGUMENT;
        // DRR: the direct window is 1 ms before to 2.5 ms after the peak; the rest, after the broadband noise is removed.
        const std::size_t d0 = peak > std::size_t(1e-3 * rate) ? peak - std::size_t(1e-3 * rate) : 0;
        const std::size_t d1 = std::min<std::size_t>(frames, peak + std::size_t(2.5e-3 * rate) + 1);
        double direct = 0.0;
        for (std::size_t i = d0; i < d1; ++i) direct += double(ir[i]) * ir[i];
        std::vector<double> e;
        e.reserve(frames - d1);
        for (std::size_t i = d1; i < frames; ++i) e.push_back(double(ir[i]) * ir[i]);
        double noise = 0.0;
        const std::size_t tail = std::max<std::size_t>(1, e.size() / 10);
        if (!e.empty()) {
            for (std::size_t i = e.size() - tail; i < e.size(); ++i) noise += e[i];
            noise /= double(tail);
        }
        // The reverberant energy up to where the decay meets the noise, less the noise in it.
        double reverberant = 0.0;
        const std::size_t block = std::max<std::size_t>(1, std::size_t(0.01 * rate));
        std::size_t limit = e.size(), loudest = 0;
        std::vector<double> env;
        for (std::size_t b = 0; b * block < e.size(); ++b) {
            const std::size_t end = std::min(e.size(), (b + 1) * block);
            double sum = 0.0;
            for (std::size_t i = b * block; i < end; ++i) sum += e[i];
            env.push_back(sum / double(end - b * block));
            if (env.back() > env[loudest]) loudest = b;
        }
        for (std::size_t b = loudest + 1; b < env.size(); ++b)
            if (env[b] < noise * 3.1623) {
                limit = b * block;
                break;
            }
        if (limit >= e.size() - tail) noise = 0.0;
        for (std::size_t i = 0; i < limit; ++i) reverberant += e[i] - noise;
        if (!(reverberant > 0.0)) return MS_ERR_INVALID_ARGUMENT;
        const Decay b500 = bandDecay(ir, frames, peak, rate, 500.0), b1k = bandDecay(ir, frames, peak, rate, 1000.0);
        const Decay b5k = bandDecay(ir, frames, peak, rate, 5000.0);
        if (!(best(b500) > 0.0 && best(b1k) > 0.0)) return MS_ERR_INVALID_ARGUMENT;
        ms_room_ir_analysis a{};
        a.rt60_seconds = float(0.5 * (best(b500) + best(b1k)));
        a.t20_seconds = b500.t20 > 0 && b1k.t20 > 0 ? float(0.5 * (b500.t20 + b1k.t20)) : 0.0f;
        a.t30_seconds = b500.t30 > 0 && b1k.t30 > 0 ? float(0.5 * (b500.t30 + b1k.t30)) : 0.0f;
        a.edt_seconds = b500.edt > 0 && b1k.edt > 0 ? float(0.5 * (b500.edt + b1k.edt)) : 0.0f;
        a.drr_db = float(10.0 * std::log10(direct / reverberant));
        a.brightness = b5k.t20 > 0.0 ? float(b5k.t20 / a.rt60_seconds) : 1.0f;
        if (analysis) *analysis = a;
        if (room) {
            room->rt60_seconds = std::clamp(a.rt60_seconds, 0.2f, 1.2f);
            room->drr_db = std::clamp(a.drr_db, -6.0f, 20.0f);
            room->early_density = 0.6f;
            room->brightness = std::clamp(a.brightness, 0.25f, 1.0f);
            // Size from the decay: the presets' rooms lie near V = 60 (RT60 / 0.5)^2.2 cubic metres.
            room->volume_m3 = std::clamp(60.0f * std::pow(a.rt60_seconds / 0.5f, 2.2f), 10.0f, 600.0f);
        }
        return MS_OK;
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
}

}  // extern "C"
