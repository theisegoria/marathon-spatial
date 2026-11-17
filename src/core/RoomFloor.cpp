// SPDX-License-Identifier: Apache-2.0
// The room floor: an eight-line feedback delay network with a Householder matrix. See marathon_spatial_room.h.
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
// Each ear reads every line with its own signs, so the ears are decorrelated; the signs are orthogonal rows.
constexpr float kLeft[kLines] = {1, -1, 1, -1, 1, -1, 1, -1};
constexpr float kRight[kLines] = {1, 1, -1, -1, 1, 1, -1, -1};

float clampf(float v, float lo, float hi, float d) { return std::clamp(std::isfinite(v) ? v : d, lo, hi); }

ms_room_floor_params sanitised(ms_room_floor_params p) {
    ms_room_floor_params d;
    ms_room_floor_params_default(&d);
    p.level_db = clampf(p.level_db, -40.0f, 0.0f, d.level_db);
    p.rt60_seconds = clampf(p.rt60_seconds, 0.1f, 1.5f, d.rt60_seconds);
    p.high_damping = clampf(p.high_damping, 1.0f, 4.0f, d.high_damping);
    p.predelay_ms = clampf(p.predelay_ms, 0.0f, 40.0f, d.predelay_ms);
    p.low_cut_hz = clampf(p.low_cut_hz, 20.0f, 400.0f, d.low_cut_hz);
    return p;
}

}  // namespace

struct ms_room_floor;
static float measureCalibration(double rate, const ms_room_floor_params& p);

struct ms_room_floor {
    double rate;
    std::atomic<std::uint32_t> sequence{0};
    ms_room_floor_params pending{};
    std::uint32_t seen{0};
    ms_room_floor_params p{};
    std::array<std::vector<float>, kLines> line;
    std::array<std::uint32_t, kLines> length{}, at{};
    std::array<float, kLines> gain{}, damp{}, state{};
    std::vector<float> pre;
    std::uint32_t preLength{}, preAt{};
    float wet{}, hpCoeff{}, hpIn{}, hpOut{};
    // Coherence: the ears' difference is high-passed at 500 Hz, so below it both ears hear the same tail.
    float sideCoeff{}, sideIn{}, sideOut{}, side2In{}, side2Out{};
    float calibration{1.0f};  // makes the tail's energy level_db under a dry impulse; measured on the control thread

    ms_room_floor(double r, const ms_room_floor_params& params) : rate(r) {
        for (int i = 0; i < kLines; ++i) {
            length[i] = std::max<std::uint32_t>(2, std::uint32_t(kLineMs[i] * 1e-3 * rate));
            line[i].assign(length[i], 0.0f);
        }
        pre.assign(std::size_t(0.041 * rate) + 2, 0.0f);
        p = pending = sanitised(params);
        design();
    }
    ms_room_floor(double r, const ms_room_floor_params& params, float cal) : ms_room_floor(r, params) {
        calibration = pendingCalibration = cal;
        design();
    }
    float pendingCalibration{1.0f};
    void design() {
        wet = p.level_db <= -39.0f ? 0.0f : calibration * std::pow(10.0f, p.level_db / 20.0f);
        // Feedback gain per line for the mid-band RT60, and a one-pole low-pass whose extra loss gives the top a decay
        // high_damping times faster (judged at 5 kHz).
        const double w = 2.0 * M_PI * 5000.0 / rate;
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
        preLength = std::uint32_t(p.predelay_ms * 1e-3 * rate) + 1;
        hpCoeff = float(std::exp(-2.0 * M_PI * p.low_cut_hz / rate));
        sideCoeff = float(std::exp(-2.0 * M_PI * 500.0 / rate));
    }
    void reset() {
        for (auto& l : line) std::fill(l.begin(), l.end(), 0.0f);
        std::fill(pre.begin(), pre.end(), 0.0f);
        state.fill(0.0f);
        at.fill(0);
        preAt = 0;
        hpIn = hpOut = sideIn = sideOut = side2In = side2Out = 0.0f;
    }
    void process(float* left, float* right, std::uint32_t frames) {
        const std::uint32_t before = sequence.load(std::memory_order_acquire);
        if (before != seen && (before & 1u) == 0) {
            const ms_room_floor_params copy = pending;
            const float cal = pendingCalibration;
            if (sequence.load(std::memory_order_acquire) == before) {
                p = copy;
                calibration = cal;
                seen = before;
                design();
            }
        }
        if (wet == 0.0f) return;
        const float norm = 1.0f / std::sqrt(float(kLines));
        for (std::uint32_t n = 0; n < frames; ++n) {
            // Mono in, high-passed, delayed.
            const float x = 0.5f * (left[n] + right[n]);
            hpOut = hpCoeff * (hpOut + x - hpIn);
            hpIn = x;
            pre[preAt] = hpOut;
            const std::uint32_t read = (preAt + std::uint32_t(pre.size()) - preLength) % std::uint32_t(pre.size());
            const float input = pre[read];
            preAt = (preAt + 1) % std::uint32_t(pre.size());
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
            // Mid stays; the side keeps only what is above 500 Hz.
            const float mid = 0.5f * (l + r), side = 0.5f * (l - r);
            sideOut = sideCoeff * (sideOut + side - sideIn);
            sideIn = side;
            side2Out = sideCoeff * (side2Out + sideOut - side2In);  // two poles: the bass is held together
            side2In = sideOut;
            left[n] += wet * norm * (mid + side2Out);
            right[n] += wet * norm * (mid - side2Out);
        }
        for (float& s : state)
            if (std::fabs(s) < 1e-30f) s = 0.0f;
    }
};

// The tail's energy for a unit impulse at 0 dB, measured once per setting, so level_db means what it says whatever the decay.
static float measureCalibration(double rate, const ms_room_floor_params& params) {
    ms_room_floor_params p = sanitised(params);
    p.level_db = 0.0f;
    ms_room_floor probe(rate, p);
    const std::uint32_t n = std::uint32_t(rate * std::min(3.0, 2.5 * p.rt60_seconds + 0.1));
    std::vector<float> l(n, 0.0f), r(n, 0.0f);
    l[0] = r[0] = 1.0f;
    for (std::uint32_t at = 0; at < n; at += 1024) probe.process(l.data() + at, r.data() + at, std::min<std::uint32_t>(1024, n - at));
    l[0] -= 1.0f;
    r[0] -= 1.0f;
    double e = 0.0;
    for (std::uint32_t i = 0; i < n; ++i) e += 0.5 * (double(l[i]) * l[i] + double(r[i]) * r[i]);
    return e > 1e-20 ? float(1.0 / std::sqrt(e)) : 1.0f;
}

extern "C" {

void ms_room_floor_params_default(ms_room_floor_params* p) {
    if (!p) return;
    p->level_db = -18.0f;
    p->rt60_seconds = 0.35f;
    p->high_damping = 2.0f;
    p->predelay_ms = 8.0f;
    p->low_cut_hz = 150.0f;
}

ms_status ms_room_floor_create(float rate, const ms_room_floor_params* params, ms_room_floor** room) {
    if (!room) return MS_ERR_INVALID_ARGUMENT;
    *room = nullptr;
    if (!(rate >= 8000.0f && rate <= 384000.0f)) return MS_ERR_INVALID_ARGUMENT;
    ms_room_floor_params chosen;
    if (params) chosen = *params;
    else ms_room_floor_params_default(&chosen);
    try {
        *room = new ms_room_floor(rate, chosen, measureCalibration(rate, chosen));
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
    return MS_OK;
}

void ms_room_floor_destroy(ms_room_floor* room) { delete room; }

ms_status ms_room_floor_set_params(ms_room_floor* room, const ms_room_floor_params* params) {
    if (!room || !params) return MS_ERR_INVALID_ARGUMENT;
    const ms_room_floor_params clean = sanitised(*params);
    float cal = 1.0f;
    try {
        cal = measureCalibration(room->rate, clean);
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
    const std::uint32_t start = room->sequence.load(std::memory_order_relaxed);
    room->sequence.store(start + 1, std::memory_order_release);
    room->pending = clean;
    room->pendingCalibration = cal;
    room->sequence.store(start + 2, std::memory_order_release);
    return MS_OK;
}

void ms_room_floor_process(void* room, float* left, float* right, uint32_t frames, uint64_t) {
    if (room && left && right) static_cast<ms_room_floor*>(room)->process(left, right, frames);
}

void ms_room_floor_reset(ms_room_floor* room) {
    if (room) room->reset();
}

}  // extern "C"
