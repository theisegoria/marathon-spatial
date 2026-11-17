// SPDX-License-Identifier: Apache-2.0
// Output dynamics: linked look-ahead compressor, ITU-R BS.1770-4 loudness meter, loudness normalisation.
// See marathon_spatial_dynamics.h.
#include "marathon_spatial/marathon_spatial_dynamics.h"

#include "Engine.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <limits>
#include <memory>
#include <new>
#include <vector>

namespace {

constexpr double kPi = 3.141592653589793;
constexpr double kDbToNeper = 0.11512925464970229;  // ln(10) / 20
constexpr std::uint32_t kMaxChannels = 32;
constexpr double kMaxLookaheadMs = 10.0;
constexpr int kShortSegments = 30;    // 3 s of 100 ms segments
constexpr int kMomentarySegments = 4; // 400 ms
// Gated blocks are kept as a histogram of 0.1 LU bins from -70 to +30 LUFS: each bin's count and summed energy. Blocks in one
// bin differ by under 0.1 LU, so gating by bin moves the integrated loudness by far less than that.
constexpr int kBins = 1000;
constexpr double kAbsoluteGate = -70.0;

struct Biquad {
    double b0{1}, b1{}, b2{}, a1{}, a2{}, z1{}, z2{};
    double run(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void clear() noexcept { z1 = z2 = 0; }
};

// K-weighting per BS.1770-4 at any rate, from the analogue prototypes that give the standard's 48 kHz coefficients exactly.
void kWeighting(double rate, Biquad& shelf, Biquad& highPass) noexcept {
    {
        const double f0 = 1681.974450955533, gainDb = 3.999843853973347, q = 0.7071752369554196;
        const double k = std::tan(kPi * f0 / rate), vh = std::pow(10.0, gainDb / 20.0), vb = std::pow(vh, 0.4996667741545416);
        const double a0 = 1.0 + k / q + k * k;
        shelf.b0 = (vh + vb * k / q + k * k) / a0;
        shelf.b1 = 2.0 * (k * k - vh) / a0;
        shelf.b2 = (vh - vb * k / q + k * k) / a0;
        shelf.a1 = 2.0 * (k * k - 1.0) / a0;
        shelf.a2 = (1.0 - k / q + k * k) / a0;
    }
    {
        const double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double k = std::tan(kPi * f0 / rate), a0 = 1.0 + k / q + k * k;
        highPass.b0 = 1.0;
        highPass.b1 = -2.0;
        highPass.b2 = 1.0;
        highPass.a1 = 2.0 * (k * k - 1.0) / a0;
        highPass.a2 = (1.0 - k / q + k * k) / a0;
    }
}

double lufs(double meanSquare) noexcept {
    return meanSquare > 0.0 ? -0.691 + 10.0 * std::log10(meanSquare) : -std::numeric_limits<double>::infinity();
}

bool inRange(float v, float lo, float hi) noexcept { return std::isfinite(v) && v >= lo && v <= hi; }

// Mean square over the newest `count` entries of a ring of 100 ms segment mean squares.
double ringMean(const std::array<double, kShortSegments>& ring, int newest, int count) noexcept {
    double sum = 0;
    for (int i = 0; i < count; ++i) sum += ring[(newest - i + kShortSegments) % kShortSegments];
    return sum / count;
}

}  // namespace

struct ms_dynamics {
    double rate;
    std::uint32_t channels;
    // Parameter handoff: the control side writes pending between two increments of sequence; the render side copies it when the
    // sequence is even and unchanged across the copy, and otherwise keeps what it had until the next block.
    std::atomic<std::uint32_t> sequence{0};
    ms_dynamics_params pending{};
    bool pendingOn{false};
    std::uint32_t seen{0};
    std::atomic<std::uint32_t> resetRequests{0};
    std::uint32_t resetsSeen{0};

    // Render side.
    ms_dynamics_params params{};
    bool on{false}, active{false};
    double blend{};  // 0 dry, 1 processed
    std::uint32_t lookahead{}, ringFrames{}, write{};
    std::vector<float> ring;  // channels x ringFrames
    double rmsCoefficient{}, attackCoefficient{}, releaseCoefficient{}, normaliseCoefficient{};
    double power{}, reductionDb{}, normaliseDb{}, normaliseTarget{};

    // Meter (render side).
    std::array<Biquad, kMaxChannels> shelf{}, highPass{};
    std::uint32_t segmentFrames{}, segmentAt{};
    double segmentEnergy{}, segmentPreEnergy{};
    std::array<double, kShortSegments> segments{}, preSegments{};
    int newest{-1}, filled{};
    std::vector<double> binEnergy;
    std::vector<std::uint64_t> binCount;
    double gatedEnergy{};
    std::uint64_t gatedCount{};

    // Published to any thread.
    std::atomic<float> momentary{-INFINITY}, shortTerm{-INFINITY}, integrated{-INFINITY}, reductionOut{0}, normaliseOut{0};

    ms_dynamics(double r, std::uint32_t c) : rate(r), channels(c) {
        ringFrames = static_cast<std::uint32_t>(std::ceil(kMaxLookaheadMs * 1e-3 * r)) + 1;
        ring.assign(static_cast<std::size_t>(channels) * ringFrames, 0.0f);
        binEnergy.assign(kBins, 0.0);
        binCount.assign(kBins, 0);
        segmentFrames = static_cast<std::uint32_t>(std::lround(0.1 * r));
        for (std::uint32_t k = 0; k < kMaxChannels; ++k) kWeighting(r, shelf[k], highPass[k]);
        ms_dynamics_params_preset(MS_DYNAMICS_OFF, &params);
        pending = params;
        design();
    }

    void design() noexcept {
        const auto coefficient = [this](double ms) { return std::exp(-1.0 / (ms * 1e-3 * rate)); };
        lookahead = std::min(ringFrames - 1, static_cast<std::uint32_t>(std::lround(params.lookahead_ms * 1e-3 * rate)));
        rmsCoefficient = 1.0 - coefficient(params.rms_ms);
        attackCoefficient = coefficient(params.attack_ms);
        releaseCoefficient = coefficient(params.release_ms);
        normaliseCoefficient = 1.0 - coefficient(params.normalise_seconds * 1e3);
    }

    // The delay line keeps its audio: it is fed while off, so turning on glides into real, delayed signal.
    void restartCompressor() noexcept {
        power = reductionDb = normaliseDb = normaliseTarget = 0.0;
    }

    void restartMeter() noexcept {
        for (std::uint32_t k = 0; k < kMaxChannels; ++k) {
            shelf[k].clear();
            highPass[k].clear();
        }
        segmentAt = 0;
        segmentEnergy = segmentPreEnergy = 0;
        segments.fill(0);
        preSegments.fill(0);
        newest = -1;
        filled = 0;
        std::fill(binEnergy.begin(), binEnergy.end(), 0.0);
        std::fill(binCount.begin(), binCount.end(), 0);
        gatedEnergy = 0;
        gatedCount = 0;
        momentary.store(-INFINITY, std::memory_order_relaxed);
        shortTerm.store(-INFINITY, std::memory_order_relaxed);
        integrated.store(-INFINITY, std::memory_order_relaxed);
    }

    // Static curve of the compressor: gain in dB (0 or less) for a detector level in dB. Soft knee per Giannoulis, Massberg
    // and Reiss (2012).
    double curve(double level) const noexcept {
        const double t = params.threshold_db, w = params.knee_db, slope = 1.0 / params.ratio - 1.0;
        const double over = level - t;
        if (2.0 * over <= -w) return 0.0;
        if (w > 0.0 && 2.0 * std::fabs(over) < w) {
            const double x = over + 0.5 * w;
            return slope * x * x / (2.0 * w);
        }
        return slope * over;
    }

    // At the end of each 100 ms segment: the momentary and short-term loudness, the gated integrated loudness, and the
    // normalisation target from the short-term loudness before normalisation.
    void closeSegment() noexcept {
        newest = (newest + 1) % kShortSegments;
        segments[newest] = segmentEnergy / segmentFrames;
        preSegments[newest] = segmentPreEnergy / segmentFrames;
        segmentEnergy = segmentPreEnergy = 0;
        segmentAt = 0;
        filled = std::min(filled + 1, kShortSegments);
        if (filled < kMomentarySegments) return;
        // A 400 ms block every 100 ms (75 % overlap), as the standard gates.
        const double block = ringMean(segments, newest, kMomentarySegments);
        const double blockLoudness = lufs(block);
        momentary.store(static_cast<float>(blockLoudness), std::memory_order_relaxed);
        shortTerm.store(static_cast<float>(lufs(ringMean(segments, newest, filled))), std::memory_order_relaxed);
        if (blockLoudness > kAbsoluteGate) {
            const int bin = std::clamp(static_cast<int>((blockLoudness - kAbsoluteGate) * 10.0), 0, kBins - 1);
            binEnergy[bin] += block;
            binCount[bin] += 1;
            gatedEnergy += block;
            gatedCount += 1;
        }
        if (gatedCount) {
            const double relativeGate = lufs(gatedEnergy / gatedCount) - 10.0;
            double energy = 0;
            std::uint64_t count = 0;
            for (int b = 0; b < kBins; ++b)
                if (binCount[b] && lufs(binEnergy[b] / binCount[b]) > relativeGate) {
                    energy += binEnergy[b];
                    count += binCount[b];
                }
            if (count) integrated.store(static_cast<float>(lufs(energy / count)), std::memory_order_relaxed);
        }
        // Normalisation follows the short-term loudness of what comes into it, once a second of it has been heard, and holds
        // through silence.
        if (on && params.normalise && filled >= 10) {
            const double before = lufs(ringMean(preSegments, newest, filled));
            if (before > kAbsoluteGate)
                normaliseTarget = std::clamp(double(params.target_lufs) - before, -double(params.max_cut_db), double(params.max_boost_db));
        } else if (!params.normalise) {
            normaliseTarget = 0.0;
        }
    }

    void process(float* const* x, std::uint32_t count, std::uint32_t frames) noexcept {
        const std::uint32_t before = sequence.load(std::memory_order_acquire);
        if (before != seen && (before & 1u) == 0) {
            const ms_dynamics_params copy = pending;
            const bool copyOn = pendingOn;
            if (sequence.load(std::memory_order_acquire) == before) {
                params = copy;
                on = copyOn;
                seen = before;
                design();
            }
        }
        const std::uint32_t resets = resetRequests.load(std::memory_order_acquire);
        if (resets != resetsSeen) {
            resetsSeen = resets;
            restartMeter();
        }
        count = std::min(count, channels);
        if (count == 0) return;
        // Off and settled: meter only, the samples untouched. Switching moves `blend` between 0 (dry) and 1 (processed) over 100 ms,
        // and with it both the delay (0 to the look-ahead, read between samples) and the gain in dB (0 to the computed gain). A
        // crossfade between the undelayed and the delayed signal would cancel any tone whose period does not divide the look-ahead;
        // gliding the delay instead bends pitch by look-ahead / 100 ms (5 % for 5 ms) for that time, and never dips.
        if (on && !active) {
            restartCompressor();
            active = true;
        }
        const double makeup = params.makeup_db, inverseCount = 1.0 / count, step = 1.0 / (0.1 * rate);
        for (std::uint32_t n = 0; n < frames; ++n) {
            double preScale = 1.0;
            if (active) {
                blend = on ? std::min(1.0, blend + step) : std::max(0.0, blend - step);
                double mid = 0;
                for (std::uint32_t c = 0; c < count; ++c) mid += x[c][n];
                mid *= inverseCount;
                power += rmsCoefficient * (mid * mid - power);
                const double target = curve(10.0 * std::log10(power + 1e-30));
                const double k = target < reductionDb ? attackCoefficient : releaseCoefficient;
                reductionDb = target + k * (reductionDb - target);
                normaliseDb += normaliseCoefficient * (normaliseTarget - normaliseDb);
                const double gain = blend == 1.0 ? std::exp((reductionDb + makeup + normaliseDb) * kDbToNeper)
                                                 : std::exp((reductionDb + makeup + normaliseDb) * blend * kDbToNeper);
                preScale = std::exp(-2.0 * normaliseDb * blend * kDbToNeper);
                const double delay = blend == 1.0 ? double(lookahead) : lookahead * blend;
                const std::uint32_t whole = static_cast<std::uint32_t>(delay);
                const double fraction = delay - whole;
                const std::uint32_t read = write >= whole ? write - whole : write + ringFrames - whole;
                const std::uint32_t older = read == 0 ? ringFrames - 1 : read - 1;
                for (std::uint32_t c = 0; c < count; ++c) {
                    float* line = ring.data() + static_cast<std::size_t>(c) * ringFrames;
                    line[write] = x[c][n];
                    const double delayed = fraction == 0.0 ? double(line[read]) : line[read] + fraction * (double(line[older]) - line[read]);
                    x[c][n] = static_cast<float>(delayed * gain);
                }
                write = write + 1 == ringFrames ? 0 : write + 1;
                if (!on && blend == 0.0) active = false;  // back to dry exactly: the rest is untouched
            } else {
                // Off: the samples stay untouched, but the look-ahead line keeps a copy of them.
                for (std::uint32_t c = 0; c < count; ++c) ring[static_cast<std::size_t>(c) * ringFrames + write] = x[c][n];
                write = write + 1 == ringFrames ? 0 : write + 1;
            }
            double energy = 0;
            for (std::uint32_t c = 0; c < count; ++c) {
                const double z = highPass[c].run(shelf[c].run(x[c][n]));
                energy += z * z;
            }
            segmentEnergy += energy;
            segmentPreEnergy += energy * preScale;
            if (++segmentAt == segmentFrames) closeSegment();
        }
        const auto flush = [](double& v) noexcept { if (std::fabs(v) < 1e-30) v = 0; };
        for (std::uint32_t c = 0; c < count; ++c) {
            flush(shelf[c].z1); flush(shelf[c].z2); flush(highPass[c].z1); flush(highPass[c].z2);
        }
        flush(power);
        reductionOut.store(static_cast<float>(active ? reductionDb * blend : 0.0), std::memory_order_relaxed);
        normaliseOut.store(static_cast<float>(active ? normaliseDb * blend : 0.0), std::memory_order_relaxed);
    }
};

extern "C" {

ms_status ms_dynamics_params_preset(ms_dynamics_preset preset, ms_dynamics_params* p) {
    if (!p || preset < 0 || preset >= MS_DYNAMICS_PRESET_COUNT) return MS_ERR_INVALID_ARGUMENT;
    *p = ms_dynamics_params{};
    p->threshold_db = 0.0f; p->ratio = 1.0f; p->knee_db = 0.0f; p->attack_ms = 10.0f; p->release_ms = 200.0f;
    p->makeup_db = 0.0f; p->lookahead_ms = 0.0f; p->rms_ms = 10.0f;
    p->normalise = 0; p->target_lufs = -23.0f; p->normalise_seconds = 10.0f; p->max_boost_db = 12.0f; p->max_cut_db = 12.0f;
    switch (preset) {
        case MS_DYNAMICS_CINEMATIC:
            p->threshold_db = -24.0f; p->ratio = 2.0f; p->knee_db = 8.0f; p->attack_ms = 10.0f; p->release_ms = 250.0f;
            p->makeup_db = 3.0f; p->lookahead_ms = 5.0f; p->rms_ms = 10.0f;
            break;
        case MS_DYNAMICS_NIGHT:
            p->threshold_db = -40.0f; p->ratio = 4.0f; p->knee_db = 10.0f; p->attack_ms = 5.0f; p->release_ms = 150.0f;
            p->makeup_db = 14.0f; p->lookahead_ms = 5.0f; p->rms_ms = 10.0f;
            break;
        case MS_DYNAMICS_SMALL_SPEAKERS:
            p->threshold_db = -30.0f; p->ratio = 3.0f; p->knee_db = 6.0f; p->attack_ms = 3.0f; p->release_ms = 100.0f;
            p->makeup_db = 8.0f; p->lookahead_ms = 3.0f; p->rms_ms = 5.0f;
            break;
        default:
            break;
    }
    return MS_OK;
}

ms_status ms_dynamics_params_validate(const ms_dynamics_params* p) {
    if (!p) return MS_ERR_INVALID_ARGUMENT;
    const bool ok = inRange(p->threshold_db, -80.0f, 0.0f) && inRange(p->ratio, 1.0f, 30.0f) && inRange(p->knee_db, 0.0f, 30.0f) &&
                    inRange(p->attack_ms, 0.1f, 500.0f) && inRange(p->release_ms, 1.0f, 5000.0f) && inRange(p->makeup_db, -24.0f, 30.0f) &&
                    inRange(p->lookahead_ms, 0.0f, float(kMaxLookaheadMs)) && inRange(p->rms_ms, 0.5f, 200.0f) &&
                    inRange(p->target_lufs, -40.0f, -5.0f) && inRange(p->normalise_seconds, 0.5f, 120.0f) &&
                    inRange(p->max_boost_db, 0.0f, 30.0f) && inRange(p->max_cut_db, 0.0f, 30.0f);
    return ok ? MS_OK : MS_ERR_INVALID_ARGUMENT;
}

ms_status ms_dynamics_create(float sample_rate, uint32_t channels, ms_dynamics** dynamics) {
    if (!dynamics) return MS_ERR_INVALID_ARGUMENT;
    *dynamics = nullptr;
    if (!(sample_rate >= 8000.0f && sample_rate <= 384000.0f) || channels == 0 || channels > kMaxChannels) return MS_ERR_INVALID_ARGUMENT;
    try {
        *dynamics = new ms_dynamics(sample_rate, channels);
    } catch (...) {
        return MS_ERR_OUT_OF_MEMORY;
    }
    return MS_OK;
}

void ms_dynamics_destroy(ms_dynamics* dynamics) { delete dynamics; }

ms_status ms_dynamics_set_params(ms_dynamics* d, const ms_dynamics_params* params) {
    if (!d) return MS_ERR_INVALID_ARGUMENT;
    if (params && ms_dynamics_params_validate(params) != MS_OK) return MS_ERR_INVALID_ARGUMENT;
    const std::uint32_t start = d->sequence.load(std::memory_order_relaxed);
    d->sequence.store(start + 1, std::memory_order_release);
    std::atomic_thread_fence(std::memory_order_release);
    if (params) d->pending = *params;
    d->pendingOn = params != nullptr;
    d->sequence.store(start + 2, std::memory_order_release);
    return MS_OK;
}

ms_status ms_dynamics_process(ms_dynamics* d, float* const* channels, uint32_t channel_count, uint32_t frames) {
    if (!d || (!channels && channel_count)) return MS_ERR_INVALID_ARGUMENT;
    for (std::uint32_t c = 0; c < channel_count; ++c)
        if (!channels[c]) return MS_ERR_INVALID_ARGUMENT;
    d->process(channels, channel_count, frames);
    return MS_OK;
}

ms_status ms_dynamics_get_loudness(const ms_dynamics* d, ms_loudness* out) {
    if (!d || !out) return MS_ERR_INVALID_ARGUMENT;
    const auto relaxed = std::memory_order_relaxed;
    out->momentary_lufs = d->momentary.load(relaxed);
    out->short_term_lufs = d->shortTerm.load(relaxed);
    out->integrated_lufs = d->integrated.load(relaxed);
    out->gain_reduction_db = d->reductionOut.load(relaxed);
    out->normalisation_db = d->normaliseOut.load(relaxed);
    return MS_OK;
}

void ms_dynamics_reset_loudness(ms_dynamics* d) {
    if (d) d->resetRequests.fetch_add(1, std::memory_order_release);
}

ms_status ms_engine_set_dynamics(ms_engine* engine, const ms_dynamics_params* params) {
    if (!engine || !engine->dynamics) return MS_ERR_INVALID_ARGUMENT;
    return ms_dynamics_set_params(engine->dynamics.get(), params);
}

ms_status ms_engine_get_loudness(ms_engine* engine, ms_loudness* loudness) {
    if (!engine || !engine->dynamics) return MS_ERR_INVALID_ARGUMENT;
    return ms_dynamics_get_loudness(engine->dynamics.get(), loudness);
}

ms_status ms_engine_reset_loudness(ms_engine* engine) {
    if (!engine || !engine->dynamics) return MS_ERR_INVALID_ARGUMENT;
    ms_dynamics_reset_loudness(engine->dynamics.get());
    return MS_OK;
}

}  // extern "C"
