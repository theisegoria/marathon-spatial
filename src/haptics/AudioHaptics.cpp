// SPDX-License-Identifier: Apache-2.0
#include "haptics/AudioHaptics.hpp"

#include <algorithm>
#include <cmath>
#include <new>

namespace mspatial::haptics {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
// The two sections of a 4th-order Butterworth filter.
constexpr double kQ4a = 0.54119610014619698, kQ4b = 1.30656296487637653;

Biquad normalise(double b0, double b1, double b2, double a0, double a1, double a2) noexcept {
    Biquad q;
    q.b0 = b0 / a0; q.b1 = b1 / a0; q.b2 = b2 / a0; q.a1 = a1 / a0; q.a2 = a2 / a0;
    return q;
}
Biquad lowpass(double hz, double q, double rate) noexcept {
    const double w = kTwoPi * std::min(hz, rate * 0.45) / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q);
    return normalise((1 - c) / 2, 1 - c, (1 - c) / 2, 1 + alpha, -2 * c, 1 - alpha);
}
Biquad highpass(double hz, double q, double rate) noexcept {
    const double w = kTwoPi * std::min(hz, rate * 0.45) / rate, c = std::cos(w), alpha = std::sin(w) / (2.0 * q);
    return normalise((1 + c) / 2, -(1 + c), (1 + c) / 2, 1 + alpha, -2 * c, 1 - alpha);
}
Biquad peak(double hz, double q, double db, double rate) noexcept {
    const double A = std::pow(10.0, db / 40.0), w = kTwoPi * std::min(hz, rate * 0.45) / rate;
    const double c = std::cos(w), alpha = std::sin(w) / (2.0 * q);
    return normalise(1 + alpha * A, -2 * c, 1 - alpha * A, 1 + alpha / A, -2 * c, 1 - alpha / A);
}
// One-pole coefficient that covers 63 % of a step in the given time.
double pole(double milliseconds, double rate) noexcept {
    return milliseconds <= 0 ? 1.0 : 1.0 - std::exp(-1.0 / (milliseconds * 0.001 * rate));
}
float finite(float value, float fallback) noexcept { return std::isfinite(value) ? value : fallback; }
float clampf(float value, float lo, float hi, float fallback) noexcept { return std::clamp(finite(value, fallback), lo, hi); }

void store(std::atomic<float>& slot, double value) noexcept { slot.store(static_cast<float>(value), std::memory_order_relaxed); }

}  // namespace

ms_audio_haptics_params sanitised(const ms_audio_haptics_params& in, double rate) noexcept {
    ms_audio_haptics_params d;
    ms_audio_haptics_params_default(&d);
    ms_audio_haptics_params p = in;
    const float top = static_cast<float>(rate * 0.45);
    p.body_low_hz = clampf(p.body_low_hz, 1.0f, 200.0f, d.body_low_hz);
    p.crossover_hz = clampf(p.crossover_hz, p.body_low_hz * 1.5f, std::min(2000.0f, top), d.crossover_hz);
    p.band_split_hz[0] = clampf(p.band_split_hz[0], p.crossover_hz * 1.2f, top * 0.5f, d.band_split_hz[0]);
    p.band_split_hz[1] = clampf(p.band_split_hz[1], p.band_split_hz[0] * 1.2f, top, d.band_split_hz[1]);
    p.body_gain = clampf(p.body_gain, 0.0f, 8.0f, d.body_gain);
    for (std::uint32_t i = 0; i < MS_AUDIO_HAPTICS_BANDS; ++i) {
        p.band_gain[i] = clampf(p.band_gain[i], 0.0f, 8.0f, d.band_gain[i]);
        p.carrier_hz[i] = clampf(p.carrier_hz[i], 20.0f, 1000.0f, d.carrier_hz[i]);
    }
    p.envelope_attack_ms = clampf(p.envelope_attack_ms, 0.1f, 100.0f, d.envelope_attack_ms);
    p.envelope_release_ms = clampf(p.envelope_release_ms, 1.0f, 2000.0f, d.envelope_release_ms);
    p.transient_gain = clampf(p.transient_gain, 0.0f, 8.0f, d.transient_gain);
    p.transient_threshold_db = clampf(p.transient_threshold_db, 1.0f, 40.0f, d.transient_threshold_db);
    p.transient_dull_hz = clampf(p.transient_dull_hz, 20.0f, 1000.0f, d.transient_dull_hz);
    p.transient_bright_hz = clampf(p.transient_bright_hz, 20.0f, 1000.0f, d.transient_bright_hz);
    p.transient_refractory_ms = clampf(p.transient_refractory_ms, 5.0f, 1000.0f, d.transient_refractory_ms);
    p.gate_db = clampf(p.gate_db, -120.0f, 0.0f, d.gate_db);
    p.loudness_exponent = clampf(p.loudness_exponent, 0.2f, 2.0f, d.loudness_exponent);
    p.width = clampf(p.width, 0.0f, 8.0f, d.width);
    p.far_hand_floor = clampf(p.far_hand_floor, 0.0f, 1.0f, d.far_hand_floor);
    p.resonance_hz = clampf(p.resonance_hz, 20.0f, 1000.0f, d.resonance_hz);
    p.resonance_db = clampf(p.resonance_db, -24.0f, 24.0f, d.resonance_db);
    p.resonance_q = clampf(p.resonance_q, 0.2f, 20.0f, d.resonance_q);
    p.drive = clampf(p.drive, 0.0f, 16.0f, d.drive);
    p.ceiling = clampf(p.ceiling, 0.01f, 1.0f, d.ceiling);
    return p;
}

AudioHaptics::AudioHaptics(double rate, const ms_audio_haptics_params& params) noexcept : rate_(rate) {
    params_ = pending_ = sanitised(params, rate);
    design();
    reset();
}

void AudioHaptics::setParams(const ms_audio_haptics_params& params) noexcept {
    const ms_audio_haptics_params clean = sanitised(params, rate_);
    const std::uint32_t start = sequence_.load(std::memory_order_relaxed);
    sequence_.store(start + 1, std::memory_order_release);
    pending_ = clean;
    sequence_.store(start + 2, std::memory_order_release);
}

void AudioHaptics::setDirection(float pan, float amount) noexcept {
    directionPan_.store(clampf(pan, -1.0f, 1.0f, 0.0f), std::memory_order_relaxed);
    directionAmount_.store(clampf(amount, 0.0f, 1.0f, 0.0f), std::memory_order_relaxed);
}

void AudioHaptics::design() noexcept {
    const ms_audio_haptics_params& p = params_;
    bodyHigh_[0].coefficients(highpass(p.body_low_hz, 0.70710678, rate_));
    bodyLow_[0].coefficients(lowpass(p.crossover_hz, kQ4a, rate_));
    bodyLow_[1].coefficients(lowpass(p.crossover_hz, kQ4b, rate_));
    upper_[0].coefficients(highpass(p.crossover_hz, kQ4a, rate_));
    upper_[1].coefficients(highpass(p.crossover_hz, kQ4b, rate_));
    for (std::uint32_t i = 0; i < 2; ++i) {
        split_[i][0].coefficients(lowpass(p.band_split_hz[i], kQ4a, rate_));
        split_[i][1].coefficients(lowpass(p.band_split_hz[i], kQ4b, rate_));
    }
    equalise_ = std::fabs(p.resonance_db) > 0.01f;
    for (Biquad& q : equaliser_) q.coefficients(equalise_ ? peak(p.resonance_hz, p.resonance_q, p.resonance_db, rate_) : Biquad{});
    for (std::uint32_t i = 0; i < kBands; ++i) logCarrier_[i] = std::log(double(p.carrier_hz[i]));
    pitchRate_ = pole(20.0, rate_);
    duckRate_ = pole(30.0, rate_);
    attack_ = pole(p.envelope_attack_ms, rate_);
    release_ = pole(p.envelope_release_ms, rate_);
    // The body's gain rides its own level, slowly enough not to bend a 30 Hz wave.
    bodyAttack_ = pole(std::max(2.0f, p.envelope_attack_ms), rate_);
    bodyRelease_ = pole(std::max(60.0f, p.envelope_release_ms), rate_);
    fastAttack_ = pole(0.3, rate_);
    fastRelease_ = pole(15.0, rate_);  // long enough that a 30 Hz wave does not look like a row of hits
    slowAttack_ = pole(30.0, rate_);
    slowRelease_ = pole(50.0, rate_);  // short enough to hear the next round of automatic fire as new
    balanceRate_ = pole(25.0, rate_);
    panRate_ = pole(8.0, rate_);
    gate_ = std::pow(10.0, p.gate_db / 20.0);
    ratio_ = std::pow(10.0, p.transient_threshold_db / 20.0);
    measureFrames_ = std::max<std::uint32_t>(1, static_cast<std::uint32_t>(0.003 * rate_));
    refractoryFrames_ = static_cast<std::uint32_t>(p.transient_refractory_ms * 0.001 * rate_);
}

void AudioHaptics::reset() noexcept {
    for (Biquad& q : bodyHigh_) q.clear();
    for (Biquad& q : bodyLow_) q.clear();
    for (Biquad& q : upper_) q.clear();
    for (auto& pair : split_) for (Biquad& q : pair) q.clear();
    for (Biquad& q : equaliser_) q.clear();
    envelope_.fill(0);
    phase_ = 0;
    duck_ = 1;
    carrierLog_ = logCarrier_[kBands / 2];
    bodyEnvelope_ = fast_ = slow_ = 0;
    levelLeft_ = levelRight_ = pan_ = 0;
    measuring_ = refractory_ = 0;
    measuredPeak_ = measuredBody_ = measuredUpper_ = 0;
    for (Click& c : clicks_) c = {};
    nextClick_ = 0;
    onsets_.store(0, std::memory_order_relaxed);
    store(meterBody_, 0); store(meterTransient_, 0); store(meterLeft_, 0); store(meterRight_, 0); store(meterPan_, 0);
    for (auto& band : meterBand_) store(band, 0);
}

void AudioHaptics::process(const float* input, std::uint32_t channels, std::uint32_t frames, float* left, float* right) noexcept {
    const std::uint32_t before = sequence_.load(std::memory_order_acquire);
    if (before != seen_ && (before & 1u) == 0) {
        const ms_audio_haptics_params copy = pending_;
        if (sequence_.load(std::memory_order_acquire) == before) {
            params_ = copy;
            seen_ = before;
            design();
        }
    }
    const ms_audio_haptics_params& p = params_;
    const double exponent = p.loudness_exponent, gate = gate_;
    // Felt amplitude for a level: nothing under the gate, a smooth start over the next 6 dB, then the loudness curve.
    const auto felt = [exponent, gate](double level) noexcept {
        if (level <= gate) return 0.0;
        const double t = std::min(1.0, (level - gate) / gate);
        return t * t * (3.0 - 2.0 * t) * std::pow(level, exponent);
    };
    const double directionPan = directionPan_.load(std::memory_order_relaxed);
    const double directionAmount = directionAmount_.load(std::memory_order_relaxed);
    const double floor = p.far_hand_floor, ceiling = p.ceiling, drive = p.drive;
    double peakBody = 0, peakTransient = 0, peakLeft = 0, peakRight = 0;
    std::array<double, kBands> peakBand{};
    std::uint32_t onsets = 0;

    for (std::uint32_t n = 0; n < frames; ++n) {
        const double l = input[n * channels], r = channels > 1 ? input[n * channels + 1] : l;
        const double mono = 0.5 * (l + r);

        // The hands' balance follows the input's own, from its two levels.
        levelLeft_ += balanceRate_ * (l * l - levelLeft_);
        levelRight_ += balanceRate_ * (r * r - levelRight_);
        const double al = std::sqrt(levelLeft_), ar = std::sqrt(levelRight_);
        const double own = al + ar > 1e-9 ? std::clamp(p.width * (ar - al) / (al + ar), -1.0, 1.0) : 0.0;
        pan_ += panRate_ * (own + directionAmount * (directionPan - own) - pan_);

        const double body = bodyLow_[1].run(bodyLow_[0].run(bodyHigh_[0].run(mono)));
        const double upper = upper_[1].run(upper_[0].run(mono));
        const double lowOfUpper = split_[0][1].run(split_[0][0].run(upper));
        const double midOfUpper = split_[1][1].run(split_[1][0].run(upper));
        const double band[kBands] = {lowOfUpper, midOfUpper - lowOfUpper, upper - midOfUpper};

        // One gain for everything, from the whole level: the loudness curve must not lift a band's leakage into the next.
        const double bodyLevel = std::fabs(body);
        bodyEnvelope_ += (bodyLevel > bodyEnvelope_ ? bodyAttack_ : bodyRelease_) * (bodyLevel - bodyEnvelope_);
        double whole = bodyEnvelope_;
        for (std::uint32_t i = 0; i < kBands; ++i) {
            const double level = std::fabs(band[i]);
            envelope_[i] += (level > envelope_[i] ? attack_ : release_) * (level - envelope_[i]);
            whole += envelope_[i];
        }
        const double gain = whole > 1e-9 ? felt(whole) / whole : 0.0;
        const double bodyOut = p.body_gain * body * gain;
        peakBody = std::max(peakBody, std::fabs(bodyOut));

        // One carrier for everything above the crossover. Its pitch is the bands' mean on a log scale, weighted by power,
        // so a brighter sound feels higher; its level is their combined level. One sine, because several beat together.
        double power = 0, logHz = 0;
        for (std::uint32_t i = 0; i < kBands; ++i) {
            const double amplitude = p.band_gain[i] * envelope_[i] * gain;
            power += amplitude * amplitude;
            logHz += amplitude * amplitude * logCarrier_[i];
            peakBand[i] = std::max(peakBand[i], amplitude);
        }
        const double weight = power;
        if (weight > 0) carrierLog_ += pitchRate_ * (logHz / weight - carrierLog_);
        phase_ += kTwoPi * std::exp(carrierLog_) / rate_;
        if (phase_ >= kTwoPi) phase_ -= kTwoPi;
        duck_ += duckRate_ * (1.0 - duck_);
        const double sustain = duck_ * std::sqrt(power) * std::sin(phase_);

        // Onsets: a fast level against a slow one.
        const double level = std::fabs(mono);
        fast_ += (level > fast_ ? fastAttack_ : fastRelease_) * (level - fast_);
        slow_ += (fast_ > slow_ ? slowAttack_ : slowRelease_) * (fast_ - slow_);
        if (refractory_ > 0) --refractory_;
        if (measuring_ > 0) {
            measuredPeak_ = std::max(measuredPeak_, fast_);
            measuredBody_ += body * body;
            measuredUpper_ += upper * upper;
            if (--measuring_ == 0) {
                const double total = measuredBody_ + measuredUpper_;
                const double brightness = total > 0 ? std::sqrt(measuredUpper_ / total) : 0.0;
                const double hz = p.transient_dull_hz * std::pow(double(p.transient_bright_hz) / p.transient_dull_hz, brightness);
                Click& click = clicks_[nextClick_];
                nextClick_ = (nextClick_ + 1) % kClicks;
                click.amplitude = p.transient_gain * felt(measuredPeak_);
                // About three cycles long: a thump rings longer than a click.
                click.decay = std::exp(-1.0 / (1.5 / hz * rate_));
                click.step = kTwoPi * hz / rate_;
                click.phase = 0;
                click.active = click.amplitude > 0;
                if (click.active) {
                    ++onsets;
                    duck_ = 0.5;  // the burst is masked by a steady buzz otherwise
                }
            }
        } else if (refractory_ == 0 && p.transient_gain > 0 && fast_ > gate && fast_ > slow_ * ratio_) {
            measuring_ = measureFrames_;
            refractory_ = refractoryFrames_ + measureFrames_;
            measuredPeak_ = fast_;
            measuredBody_ = measuredUpper_ = 0;
        }
        double transient = 0;
        for (Click& click : clicks_) {
            if (!click.active) continue;
            transient += click.amplitude * std::sin(click.phase);
            click.phase += click.step;
            click.amplitude *= click.decay;
            if (click.amplitude < 1e-5) click.active = false;
        }
        peakTransient = std::max(peakTransient, std::fabs(transient));

        const double sum = drive * (bodyOut + sustain + transient);
        const double angle = (pan_ + 1.0) * (kPi / 4.0);
        double outLeft = sum * (floor + (1.0 - floor) * std::cos(angle));
        double outRight = sum * (floor + (1.0 - floor) * std::sin(angle));
        if (equalise_) {
            outLeft = equaliser_[0].run(outLeft);
            outRight = equaliser_[1].run(outRight);
        }
        outLeft = ceiling * std::tanh(outLeft / ceiling);
        outRight = ceiling * std::tanh(outRight / ceiling);
        left[n] = static_cast<float>(outLeft);
        right[n] = static_cast<float>(outRight);
        peakLeft = std::max(peakLeft, std::fabs(outLeft));
        peakRight = std::max(peakRight, std::fabs(outRight));
    }

    // Keep denormals out of the recursive states across silent stretches.
    const auto flush = [](double& v) noexcept { if (std::fabs(v) < 1e-30) v = 0; };
    for (Biquad* q : {&bodyHigh_[0], &bodyLow_[0], &bodyLow_[1], &upper_[0], &upper_[1], &split_[0][0], &split_[0][1], &split_[1][0], &split_[1][1],
                      &equaliser_[0], &equaliser_[1]}) {
        flush(q->z1);
        flush(q->z2);
    }
    for (double& e : envelope_) flush(e);
    flush(bodyEnvelope_); flush(fast_); flush(slow_); flush(levelLeft_); flush(levelRight_);

    store(meterBody_, peakBody);
    store(meterTransient_, peakTransient);
    store(meterLeft_, peakLeft);
    store(meterRight_, peakRight);
    store(meterPan_, pan_);
    for (std::uint32_t i = 0; i < kBands; ++i) store(meterBand_[i], peakBand[i]);
    if (onsets) onsets_.fetch_add(onsets, std::memory_order_relaxed);
}

void AudioHaptics::meter(ms_audio_haptics_meter& out) const noexcept {
    out.body = meterBody_.load(std::memory_order_relaxed);
    for (std::uint32_t i = 0; i < kBands; ++i) out.band[i] = meterBand_[i].load(std::memory_order_relaxed);
    out.transient = meterTransient_.load(std::memory_order_relaxed);
    out.left = meterLeft_.load(std::memory_order_relaxed);
    out.right = meterRight_.load(std::memory_order_relaxed);
    out.pan = meterPan_.load(std::memory_order_relaxed);
    out.onsets = onsets_.load(std::memory_order_relaxed);
}

}  // namespace mspatial::haptics

struct ms_audio_haptics {
    mspatial::haptics::AudioHaptics converter;
    ms_audio_haptics(double rate, const ms_audio_haptics_params& params) noexcept : converter(rate, params) {}
};

extern "C" {

void ms_audio_haptics_params_default(ms_audio_haptics_params* p) {
    if (!p) return;
    p->body_low_hz = 20.0f;
    p->crossover_hz = 280.0f;
    p->band_split_hz[0] = 1200.0f;
    p->band_split_hz[1] = 5000.0f;
    p->body_gain = 1.0f;
    p->band_gain[0] = 0.7f; p->band_gain[1] = 0.5f; p->band_gain[2] = 0.35f;
    p->carrier_hz[0] = 95.0f; p->carrier_hz[1] = 165.0f; p->carrier_hz[2] = 255.0f;
    p->envelope_attack_ms = 1.5f;
    p->envelope_release_ms = 22.0f;
    p->transient_gain = 0.9f;
    p->transient_threshold_db = 8.0f;
    p->transient_dull_hz = 70.0f;
    p->transient_bright_hz = 300.0f;
    p->transient_refractory_ms = 30.0f;
    p->gate_db = -48.0f;
    p->loudness_exponent = 0.65f;
    p->width = 1.6f;
    p->far_hand_floor = 0.12f;
    p->resonance_hz = 160.0f;
    p->resonance_db = 0.0f;
    p->resonance_q = 2.0f;
    p->drive = 1.0f;
    p->ceiling = 0.95f;
}

ms_status ms_audio_haptics_params_preset(ms_audio_haptics_preset preset, ms_audio_haptics_params* p) {
    if (!p || preset < 0 || preset >= MS_AUDIO_HAPTICS_PRESET_COUNT) return MS_ERR_INVALID_ARGUMENT;
    ms_audio_haptics_params_default(p);
    const auto bands = [p](float a, float b, float c) { p->band_gain[0] = a; p->band_gain[1] = b; p->band_gain[2] = c; };
    switch (preset) {
        case MS_AUDIO_HAPTICS_GENERAL: break;
        case MS_AUDIO_HAPTICS_WEAPON:
            p->body_gain = 1.1f; bands(0.5f, 0.4f, 0.3f);
            p->transient_gain = 1.2f; p->transient_threshold_db = 6.0f; p->envelope_release_ms = 14.0f;
            break;
        case MS_AUDIO_HAPTICS_EXPLOSION:
            p->body_gain = 1.4f; bands(0.6f, 0.3f, 0.15f);
            p->transient_dull_hz = 55.0f; p->transient_bright_hz = 140.0f; p->transient_gain = 1.0f;
            p->envelope_release_ms = 60.0f; p->loudness_exponent = 0.6f;
            break;
        case MS_AUDIO_HAPTICS_IMPACT:
            bands(0.8f, 0.6f, 0.45f); p->transient_gain = 1.1f; p->envelope_release_ms = 25.0f;
            break;
        case MS_AUDIO_HAPTICS_FOOTSTEP:
            p->body_gain = 0.8f; bands(0.3f, 0.2f, 0.1f); p->transient_gain = 1.0f;
            p->envelope_release_ms = 12.0f; p->gate_db = -44.0f;
            break;
        case MS_AUDIO_HAPTICS_AMBIENCE:
            p->body_gain = 0.5f; bands(0.15f, 0.08f, 0.0f); p->transient_gain = 0.0f;
            p->envelope_release_ms = 80.0f; p->gate_db = -38.0f; p->loudness_exponent = 0.8f;
            break;
        case MS_AUDIO_HAPTICS_MUSIC:
            bands(0.35f, 0.2f, 0.05f); p->transient_gain = 0.7f; p->transient_threshold_db = 9.0f;
            p->envelope_release_ms = 30.0f; p->width = 1.2f;
            break;
        case MS_AUDIO_HAPTICS_VOICE:
            p->body_gain = 0.0f; bands(0.0f, 0.0f, 0.0f); p->transient_gain = 0.0f;
            break;
        default: break;
    }
    return MS_OK;
}

const char* ms_audio_haptics_preset_name(ms_audio_haptics_preset preset) {
    switch (preset) {
        case MS_AUDIO_HAPTICS_GENERAL: return "general";
        case MS_AUDIO_HAPTICS_WEAPON: return "weapon";
        case MS_AUDIO_HAPTICS_EXPLOSION: return "explosion";
        case MS_AUDIO_HAPTICS_IMPACT: return "impact";
        case MS_AUDIO_HAPTICS_FOOTSTEP: return "footstep";
        case MS_AUDIO_HAPTICS_AMBIENCE: return "ambience";
        case MS_AUDIO_HAPTICS_MUSIC: return "music";
        case MS_AUDIO_HAPTICS_VOICE: return "voice";
        default: return "";
    }
}

ms_status ms_audio_haptics_create(float sample_rate, const ms_audio_haptics_params* params, ms_audio_haptics** haptics) {
    if (!haptics) return MS_ERR_INVALID_ARGUMENT;
    *haptics = nullptr;
    if (!(sample_rate >= 2000.0f && sample_rate <= 384000.0f)) return MS_ERR_INVALID_ARGUMENT;
    ms_audio_haptics_params chosen;
    if (params) chosen = *params;
    else ms_audio_haptics_params_default(&chosen);
    ms_audio_haptics* made = new (std::nothrow) ms_audio_haptics(sample_rate, chosen);
    if (!made) return MS_ERR_OUT_OF_MEMORY;
    *haptics = made;
    return MS_OK;
}

void ms_audio_haptics_destroy(ms_audio_haptics* haptics) { delete haptics; }

ms_status ms_audio_haptics_set_params(ms_audio_haptics* haptics, const ms_audio_haptics_params* params) {
    if (!haptics || !params) return MS_ERR_INVALID_ARGUMENT;
    haptics->converter.setParams(*params);
    return MS_OK;
}

void ms_audio_haptics_set_direction(ms_audio_haptics* haptics, float pan, float amount) {
    if (haptics) haptics->converter.setDirection(pan, amount);
}

ms_status ms_audio_haptics_process(ms_audio_haptics* haptics, const float* input, uint32_t channels, uint32_t frames, float* left,
                                   float* right) {
    if (!haptics || !input || !left || !right || channels < 1 || channels > 2) return MS_ERR_INVALID_ARGUMENT;
    haptics->converter.process(input, channels, frames, left, right);
    return MS_OK;
}

void ms_audio_haptics_reset(ms_audio_haptics* haptics) {
    if (haptics) haptics->converter.reset();
}

void ms_audio_haptics_get_meter(const ms_audio_haptics* haptics, ms_audio_haptics_meter* meter) {
    if (!haptics || !meter) return;
    haptics->converter.meter(*meter);
}

}  // extern "C"
