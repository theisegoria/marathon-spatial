// SPDX-License-Identifier: Apache-2.0
// Equal-loudness compensation: ISO 226:2023 contour differences as a fitted biquad bank. See marathon_spatial_loudness.h.
#include "marathon_spatial/marathon_spatial_loudness.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <new>
#include <vector>

namespace {

constexpr double kTwoPi = 6.283185307179586;
constexpr double kMinPhon = 20.0, kMaxPhon = 90.0;

// ISO 226:2023 Table 1: exponent of loudness perception alpha_f, transfer-function magnitude L_U (dB, normalised at 1 kHz)
// and hearing threshold T_f (dB SPL), at the 29 preferred one-third-octave frequencies.
constexpr int kBands = 29;
constexpr double kFreq[kBands] = {20,   25,   31.5, 40,   50,   63,   80,   100,  125,  160,  200,   250,  315,  400, 500,
                                  630,  800,  1000, 1250, 1600, 2000, 2500, 3150, 4000, 5000, 6300, 8000, 10000, 12500};
constexpr double kAlpha[kBands] = {0.635, 0.602, 0.569, 0.537, 0.509, 0.482, 0.456, 0.433, 0.412, 0.391,
                                   0.373, 0.357, 0.343, 0.330, 0.320, 0.311, 0.303, 0.300, 0.295, 0.292,
                                   0.290, 0.290, 0.289, 0.289, 0.289, 0.293, 0.303, 0.323, 0.354};
constexpr double kLU[kBands] = {-31.5, -27.2, -23.1, -19.3, -16.1, -13.1, -10.4, -8.2, -6.3, -4.6, -3.2, -2.1, -1.2, -0.5, 0.0,
                                0.4,   0.5,   0.0,   -2.7,  -4.2,  -1.2,  1.4,   2.3,  1.0,  -2.3, -7.2, -11.2, -10.9, -3.5};
constexpr double kTf[kBands] = {78.1, 68.7, 59.5, 51.1, 44.0, 37.5, 31.5, 26.5, 22.1, 17.9, 14.4, 11.4, 8.6, 6.2, 4.4,
                                3.0,  2.2,  2.4,  3.5,  1.7,  -1.3, -4.2, -6.0, -5.4, -1.5, 6.0,  12.6, 13.9, 12.3};

double clampPhon(double phon) noexcept { return std::clamp(std::isfinite(phon) ? phon : 83.0, kMinPhon, kMaxPhon); }

// ISO 226:2023 formula (1): L_f = (10/a_f) lg[(4e-10)^(0.3-a_f) (10^(0.03 L_N) - 10^0.072) + 10^(a_f (T_f+L_U)/10)] - L_U.
double contourAt(int i, double phon) noexcept {
    const double a = kAlpha[i];
    const double inner = std::pow(4e-10, 0.3 - a) * (std::pow(10.0, 0.03 * phon) - std::pow(10.0, 0.072)) +
                         std::pow(10.0, a * (kTf[i] + kLU[i]) / 10.0);
    return 10.0 / a * std::log10(inner) - kLU[i];
}

// Index of the lower neighbour and the weight of the upper, in log frequency; held beyond the table.
void locate(double hz, int& lo, double& t) noexcept {
    if (!(hz > kFreq[0])) { lo = 0; t = 0; return; }
    if (hz >= kFreq[kBands - 1]) { lo = kBands - 2; t = 1; return; }
    lo = 0;
    while (kFreq[lo + 1] <= hz) ++lo;
    t = std::log(hz / kFreq[lo]) / std::log(kFreq[lo + 1] / kFreq[lo]);
}

double spl(double phon, double hz) noexcept {
    int lo; double t;
    locate(hz, lo, t);
    phon = clampPhon(phon);
    return (1 - t) * contourAt(lo, phon) + t * contourAt(lo + 1, phon);
}

float clampf(float v, float lo, float hi, float fallback) noexcept { return std::clamp(std::isfinite(v) ? v : fallback, lo, hi); }

ms_loudness_comp_params sanitised(ms_loudness_comp_params p) noexcept {
    ms_loudness_comp_params d;
    ms_loudness_comp_params_default(&d);
    p.enabled = p.enabled ? 1 : 0;
    p.reference_phon = float(clampPhon(p.reference_phon));
    p.listening_phon = float(clampPhon(p.listening_phon));
    p.amount = clampf(p.amount, 0.0f, 1.0f, d.amount);
    p.max_boost_db = clampf(p.max_boost_db, 0.0f, 24.0f, d.max_boost_db);
    return p;
}

bool isFlat(const ms_loudness_comp_params& p) noexcept {
    return !p.enabled || p.amount <= 0.0f || p.max_boost_db <= 0.0f || p.listening_phon == p.reference_phon;
}

// Target correction, from sanitised params.
double target(const ms_loudness_comp_params& p, double hz) noexcept {
    if (isFlat(p)) return 0.0;
    const double ll = p.listening_phon, lr = p.reference_phon;
    const auto diff = [&](double f) { return (spl(ll, f) - ll) - (spl(lr, f) - lr); };
    const double d = p.amount * (diff(hz) - diff(1000.0));   // the formula is exact at 1 kHz; this removes rounding
    return std::clamp(d, -double(p.max_boost_db), double(p.max_boost_db));
}

// The bank: fixed kinds, corners and Qs; only gains move.
enum class Kind { LowShelf, Peak, HighShelf };
struct BandSpec { Kind kind; double hz, q; };
constexpr int kStages = 5;
constexpr BandSpec kBank[kStages] = {{Kind::LowShelf, 40.0, 0.7},  {Kind::LowShelf, 150.0, 0.6}, {Kind::LowShelf, 500.0, 0.6},
                                     {Kind::Peak, 3000.0, 0.7},    {Kind::HighShelf, 11000.0, 0.8}};
using Gains = std::array<float, kStages>;

struct Coeffs { double b0{1}, b1{}, b2{}, a1{}, a2{}; };

// RBJ cookbook shelves and peak; c and s are cos and sin of the corner's normalised angle.
Coeffs design(Kind kind, double c, double s, double q, double gainDb) noexcept {
    const double A = std::pow(10.0, gainDb / 40.0), alpha = s / (2.0 * q);
    double b0, b1, b2, a0, a1, a2;
    if (kind == Kind::Peak) {
        b0 = 1 + alpha * A; b1 = -2 * c; b2 = 1 - alpha * A;
        a0 = 1 + alpha / A; a1 = -2 * c; a2 = 1 - alpha / A;
    } else {
        const double sa = 2 * std::sqrt(A) * alpha;
        const double sign = kind == Kind::LowShelf ? 1.0 : -1.0;
        b0 = A * ((A + 1) - sign * (A - 1) * c + sa);
        b1 = sign * 2 * A * ((A - 1) - sign * (A + 1) * c);
        b2 = A * ((A + 1) - sign * (A - 1) * c - sa);
        a0 = (A + 1) + sign * (A - 1) * c + sa;
        a1 = -sign * 2 * ((A - 1) + sign * (A + 1) * c);
        a2 = (A + 1) + sign * (A - 1) * c - sa;
    }
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

double cornerAngle(double hz, double rate) noexcept { return kTwoPi * std::min(hz, rate * 0.45) / rate; }

double magnitudeDb(const Coeffs& k, double hz, double rate) noexcept {
    const std::complex<double> z1 = std::polar(1.0, -kTwoPi * hz / rate), z2 = z1 * z1;
    const std::complex<double> h = (k.b0 + k.b1 * z1 + k.b2 * z2) / (1.0 + k.a1 * z1 + k.a2 * z2);
    return 20.0 * std::log10(std::max(std::abs(h), 1e-12));
}

double stageDb(int i, double gainDb, double hz, double rate) noexcept {
    const double w = cornerAngle(kBank[i].hz, rate);
    return magnitudeDb(design(kBank[i].kind, std::cos(w), std::sin(w), kBank[i].q, gainDb), hz, rate);
}

// Levenberg-Marquardt on the gains: dB responses add over the stages, and each stage's depends on its own gain alone.
Gains fit(const ms_loudness_comp_params& p, double rate) noexcept {
    Gains g{};
    if (isFlat(p)) return g;
    constexpr int kPoints = 96;
    std::array<double, kPoints> hz{}, want{}, weight{};
    const double top = std::min(14000.0, rate * 0.45);
    for (int n = 0; n < kPoints; ++n) {
        hz[n] = 25.0 * std::pow(top / 25.0, n / double(kPoints - 1));
        want[n] = target(p, hz[n]);
        weight[n] = (hz[n] >= 40.0 && hz[n] <= 12000.0) ? 1.0 : 0.3;
    }
    std::array<double, kStages> gain{};
    std::array<std::array<double, kPoints>, kStages> part{}, slope{};
    const auto evaluate = [&](const std::array<double, kStages>& at, std::array<std::array<double, kPoints>, kStages>& out) {
        for (int i = 0; i < kStages; ++i) for (int n = 0; n < kPoints; ++n) out[i][n] = stageDb(i, at[i], hz[n], rate);
    };
    const auto cost = [&](const std::array<std::array<double, kPoints>, kStages>& parts) {
        double sum = 0;
        for (int n = 0; n < kPoints; ++n) {
            double r = -want[n];
            for (int i = 0; i < kStages; ++i) r += parts[i][n];
            sum += weight[n] * weight[n] * r * r;
        }
        return sum;
    };
    evaluate(gain, part);
    double current = cost(part), lambda = 1e-3;
    bool converged = false;
    for (int iteration = 0; iteration < 40 && !converged && current > 1e-10; ++iteration) {
        constexpr double h = 0.01;
        for (int i = 0; i < kStages; ++i)
            for (int n = 0; n < kPoints; ++n) slope[i][n] = (stageDb(i, gain[i] + h, hz[n], rate) - part[i][n]) / h;
        std::array<std::array<double, kStages>, kStages> jtj{};
        std::array<double, kStages> jtr{};
        for (int n = 0; n < kPoints; ++n) {
            double r = -want[n];
            for (int i = 0; i < kStages; ++i) r += part[i][n];
            const double w2 = weight[n] * weight[n];
            for (int i = 0; i < kStages; ++i) {
                jtr[i] += w2 * slope[i][n] * r;
                for (int j = 0; j < kStages; ++j) jtj[i][j] += w2 * slope[i][n] * slope[j][n];
            }
        }
        bool improved = false;
        for (int attempt = 0; attempt < 8 && !improved; ++attempt) {
            // Solve (JtJ + lambda diag) step = -Jtr by Gaussian elimination with partial pivoting.
            std::array<std::array<double, kStages + 1>, kStages> m{};
            for (int i = 0; i < kStages; ++i) {
                for (int j = 0; j < kStages; ++j) m[i][j] = jtj[i][j] + (i == j ? lambda * (jtj[i][i] + 1e-9) : 0.0);
                m[i][kStages] = -jtr[i];
            }
            for (int col = 0; col < kStages; ++col) {
                int pivot = col;
                for (int r = col + 1; r < kStages; ++r) if (std::fabs(m[r][col]) > std::fabs(m[pivot][col])) pivot = r;
                std::swap(m[col], m[pivot]);
                if (std::fabs(m[col][col]) < 1e-300) m[col][col] = 1e-300;
                for (int r = col + 1; r < kStages; ++r) {
                    const double f = m[r][col] / m[col][col];
                    for (int c = col; c <= kStages; ++c) m[r][c] -= f * m[col][c];
                }
            }
            std::array<double, kStages> step{}, trial{};
            for (int r = kStages - 1; r >= 0; --r) {
                double v = m[r][kStages];
                for (int c = r + 1; c < kStages; ++c) v -= m[r][c] * step[c];
                step[r] = v / m[r][r];
            }
            for (int i = 0; i < kStages; ++i) trial[i] = std::clamp(gain[i] + step[i], -30.0, 30.0);
            std::array<std::array<double, kPoints>, kStages> trialPart{};
            evaluate(trial, trialPart);
            const double trialCost = cost(trialPart);
            if (std::isfinite(trialCost) && trialCost < current) {
                const double gainChange = current - trialCost;
                gain = trial; part = trialPart; current = trialCost;
                lambda = std::max(lambda * 0.3, 1e-7);
                improved = true;
                converged = gainChange < 1e-9;
            } else {
                lambda *= 10.0;
            }
        }
        if (!improved) break;
    }
    for (int i = 0; i < kStages; ++i) g[i] = float(gain[i]);
    return g;
}

struct State { double z1{}, z2{}; };

constexpr std::uint32_t kGlideBlock = 32;   // samples between gain steps while gliding; coefficients ramp linearly in between

}  // namespace

struct ms_loudness_comp {
    double rate;
    std::uint32_t channels;
    ms_loudness_comp_params params{};   // control thread's copy
    std::atomic<std::uint32_t> sequence{0};
    Gains pending{};
    std::uint32_t seen{0};
    Gains goal{}, now{};                 // render thread: fitted gains and the gliding ones, in dB
    std::array<double, kStages> cosW{}, sinW{};
    std::array<Coeffs, kStages> coeffs{};   // shared by every channel
    std::vector<std::array<State, kStages>> state;
    double glide{};
    bool flat{true};

    ms_loudness_comp(double r, std::uint32_t c) : rate(r), channels(c), state(c) {
        ms_loudness_comp_params_default(&params);
        for (int i = 0; i < kStages; ++i) {
            const double w = cornerAngle(kBank[i].hz, rate);
            cosW[i] = std::cos(w);
            sinW[i] = std::sin(w);
        }
        glide = 1.0 - std::exp(-double(kGlideBlock) / (0.05 * rate));
    }
    void clear() noexcept {
        for (auto& channel : state) for (State& q : channel) q.z1 = q.z2 = 0;
    }
    Coeffs coeffsFor(int i) const noexcept { return design(kBank[i].kind, cosW[i], sinW[i], kBank[i].q, now[i]); }
    void applyGains() noexcept {
        for (int i = 0; i < kStages; ++i) coeffs[i] = coeffsFor(i);
    }
    void take() noexcept {
        const std::uint32_t before = sequence.load(std::memory_order_acquire);
        if (before != seen && (before & 1u) == 0) {
            const Gains copy = pending;
            std::atomic_thread_fence(std::memory_order_acquire);
            if (sequence.load(std::memory_order_relaxed) == before) {
                goal = copy;
                seen = before;
            }
        }
    }
    void reset() noexcept {
        take();
        now = goal;
        clear();
        applyGains();
        flat = std::all_of(now.begin(), now.end(), [](float g) { return g == 0.0f; });
    }
    void process(float* const* io, std::uint32_t frames) noexcept {
        take();
        const bool settled = now == goal;
        const bool goalFlat = std::all_of(goal.begin(), goal.end(), [](float g) { return g == 0.0f; });
        if (settled && goalFlat) {
            if (!flat) { clear(); flat = true; }
            return;   // bit-exact passthrough
        }
        flat = false;
        for (std::uint32_t start = 0; start < frames; start += kGlideBlock) {
            const std::uint32_t count = std::min(kGlideBlock, frames - start);
            const bool gliding = now != goal;
            std::array<Coeffs, kStages> next = coeffs, step{};
            if (gliding) {
                const double share = glide * count / double(kGlideBlock);
                for (int i = 0; i < kStages; ++i) {
                    const float moved = float(now[i] + share * (goal[i] - now[i]));
                    now[i] = std::fabs(goal[i] - moved) < 1e-3f ? goal[i] : moved;
                    next[i] = coeffsFor(i);
                    const double inv = 1.0 / count;
                    step[i] = {(next[i].b0 - coeffs[i].b0) * inv, (next[i].b1 - coeffs[i].b1) * inv, (next[i].b2 - coeffs[i].b2) * inv,
                               (next[i].a1 - coeffs[i].a1) * inv, (next[i].a2 - coeffs[i].a2) * inv};
                }
            }
            for (std::uint32_t c = 0; c < channels; ++c) {
                float* x = io[c] + start;
                std::array<State, kStages>& chain = state[c];
                std::array<Coeffs, kStages> k = coeffs;
                for (std::uint32_t n = 0; n < count; ++n) {
                    double v = x[n];
                    for (int i = 0; i < kStages; ++i) {
                        if (gliding) {   // a ramp between two stable designs a fraction of a dB apart: no steps, no zipper
                            k[i].b0 += step[i].b0; k[i].b1 += step[i].b1; k[i].b2 += step[i].b2;
                            k[i].a1 += step[i].a1; k[i].a2 += step[i].a2;
                        }
                        State& q = chain[i];
                        const double y = k[i].b0 * v + q.z1;
                        q.z1 = k[i].b1 * v - k[i].a1 * y + q.z2;
                        q.z2 = k[i].b2 * v - k[i].a2 * y;
                        v = y;
                    }
                    x[n] = static_cast<float>(v);
                }
            }
            coeffs = next;
            if (now == goal && goalFlat) {   // glided back to flat: the rest of the block passes untouched
                clear();
                flat = true;
                break;
            }
        }
        for (auto& channel : state)
            for (State& q : channel) {
                if (std::fabs(q.z1) < 1e-30) q.z1 = 0;
                if (std::fabs(q.z2) < 1e-30) q.z2 = 0;
            }
    }
};

extern "C" {

void ms_loudness_comp_params_default(ms_loudness_comp_params* p) {
    if (!p) return;
    p->enabled = 1;
    p->reference_phon = 83.0f;
    p->listening_phon = 83.0f;
    p->amount = 1.0f;
    p->max_boost_db = 12.0f;
}

float ms_loudness_comp_phon_for_volume(float reference_phon, float volume_db) {
    const double ref = clampPhon(reference_phon);
    return float(clampPhon(ref + (std::isfinite(volume_db) ? volume_db : 0.0f)));
}

float ms_iso226_spl(float phon, float hz) { return float(spl(phon, std::isfinite(hz) ? hz : 1000.0f)); }

float ms_loudness_comp_response(const ms_loudness_comp_params* params, float hz) {
    if (!params || !std::isfinite(hz)) return 0.0f;
    return float(target(sanitised(*params), hz));
}

ms_status ms_loudness_comp_filter_response(const ms_loudness_comp_params* params, float sample_rate, const float* hz, float* db,
                                           uint32_t count) {
    if (!params || (count && (!hz || !db)) || !(sample_rate >= 8000.0f && sample_rate <= 384000.0f)) return MS_ERR_INVALID_ARGUMENT;
    const Gains g = fit(sanitised(*params), sample_rate);
    for (uint32_t n = 0; n < count; ++n) {
        double sum = 0;
        if (std::isfinite(hz[n]) && hz[n] > 0.0f && hz[n] < sample_rate * 0.5f)
            for (int i = 0; i < kStages; ++i) sum += stageDb(i, g[i], hz[n], sample_rate);
        db[n] = float(sum);
    }
    return MS_OK;
}

ms_status ms_loudness_comp_create(const ms_loudness_comp_desc* desc, ms_loudness_comp** comp) {
    if (!comp) return MS_ERR_INVALID_ARGUMENT;
    *comp = nullptr;
    if (!desc || !(desc->sample_rate >= 8000.0f && desc->sample_rate <= 384000.0f) || desc->channels < 1 ||
        desc->channels > MS_LOUDNESS_COMP_MAX_CHANNELS)
        return MS_ERR_INVALID_ARGUMENT;
    try {
        *comp = new ms_loudness_comp(desc->sample_rate, desc->channels);
    } catch (...) {
        return MS_ERR_OUT_OF_MEMORY;
    }
    return MS_OK;
}

void ms_loudness_comp_destroy(ms_loudness_comp* comp) { delete comp; }

ms_status ms_loudness_comp_set_params(ms_loudness_comp* comp, const ms_loudness_comp_params* params) {
    if (!comp || !params) return MS_ERR_INVALID_ARGUMENT;
    comp->params = sanitised(*params);
    const Gains fitted = fit(comp->params, comp->rate);
    const std::uint32_t start = comp->sequence.load(std::memory_order_relaxed);
    comp->sequence.store(start + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    comp->pending = fitted;
    comp->sequence.store(start + 2, std::memory_order_release);
    return MS_OK;
}

ms_status ms_loudness_comp_process(ms_loudness_comp* comp, float* const* io, uint32_t frames) {
    if (!comp || (frames && !io)) return MS_ERR_INVALID_ARGUMENT;
    for (uint32_t c = 0; frames && c < comp->channels; ++c) if (!io[c]) return MS_ERR_INVALID_ARGUMENT;
    comp->process(io, frames);
    return MS_OK;
}

void ms_loudness_comp_reset(ms_loudness_comp* comp) {
    if (comp) comp->reset();
}

}  // extern "C"
