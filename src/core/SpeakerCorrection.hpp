// SPDX-License-Identifier: Apache-2.0
// Per-speaker correction on the engine's output: a few biquads, a level trim, a polarity and a fractional delay per channel, as a
// speaker calibration gives them (marathon_spatial_speaker_cal.h). Set on the control side under a sequence lock; the render side
// copies it between blocks and runs without allocating. Off, it touches nothing.
#pragma once
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "Dsp.hpp"

namespace mspatial::core {

struct SpeakerCorrectionDesign {
    static constexpr std::uint32_t kStages = 16, kChannels = 3;
    struct Channel {
        Biquad stages[kStages];
        std::uint32_t count = 0;
        float gain = 1.0f;     // trim and polarity
        float delay = 0.0f;    // samples
    } channel[kChannels];
    bool on = false;
};

class SpeakerCorrectionStage {
public:
    static constexpr std::uint32_t kRing = 8192;  // holds 20 ms at 192 kHz and the interpolator's taps

    void set(const SpeakerCorrectionDesign& d) noexcept {
        const std::uint32_t start = sequence_.load(std::memory_order_relaxed);
        sequence_.store(start + 1, std::memory_order_release);
        pending_ = d;
        sequence_.store(start + 2, std::memory_order_release);
    }

    // The filters, on the finished pair (c 0 or 1) before dynamics and bass management, so a subwoofer fed from the pair gets the
    // shared bass correction too. Call with c = 0 first in each block: it takes up a new design.
    void processFilters(std::uint32_t c, float* x, std::uint32_t B, std::uint64_t& ops) noexcept {
        if (c == 0) update();
        if (!current_.on || c >= 2) return;
        SpeakerCorrectionDesign::Channel& ch = current_.channel[c];
        for (std::uint32_t i = 0; i < ch.count; ++i) state_[c][i].process(x, B);
        ops += 10ull * B * ch.count;
    }

    // Delay, trim and polarity on each output channel (0, 1 the mains, 2 the subwoofer) after bass management, so a main's delay does
    // not reach the subwoofer through its feed. Before the limiter.
    void processDelayGain(std::uint32_t c, float* x, std::uint32_t B, std::uint64_t& ops) noexcept {
        if (!current_.on || c >= SpeakerCorrectionDesign::kChannels) return;
        SpeakerCorrectionDesign::Channel& ch = current_.channel[c];
        if (ch.delay > 0.0f) {
            // A ring of past input; each output reads it ch.delay samples back through the 8-tap windowed sinc.
            float* ring = ring_[c];
            const auto whole = static_cast<std::uint32_t>(ch.delay);
            const float fraction = ch.delay - static_cast<float>(whole);
            std::uint32_t w = write_[c];
            float taps[SincTable::kTaps];
            for (std::uint32_t n = 0; n < B; ++n) {
                ring[w & (kRing - 1)] = x[n];
                // The sample at w - delay lies between w - whole - 1 and w - whole: centre on w - whole - 1, at 1 - fraction.
                const std::uint32_t centre = w - whole - (fraction > 0.0f ? 1u : 0u);
                for (int k = 0; k < SincTable::kTaps; ++k) taps[k] = ring[(centre + static_cast<std::uint32_t>(k) - 3u) & (kRing - 1)];
                x[n] = fraction > 0.0f ? sincSample(taps + 3, 1.0f - fraction) : taps[3];
                ++w;
            }
            write_[c] = w;
            ops += 18ull * B;
        }
        if (ch.gain != 1.0f)
            for (std::uint32_t n = 0; n < B; ++n) x[n] *= ch.gain;
    }

private:
    void update() noexcept {
        const std::uint32_t seq = sequence_.load(std::memory_order_acquire);
        if (seq == seen_ || (seq & 1u)) return;
        const SpeakerCorrectionDesign copy = pending_;
        if (sequence_.load(std::memory_order_acquire) != seq) return;
        const bool fresh = !current_.on;
        for (std::uint32_t c = 0; c < SpeakerCorrectionDesign::kChannels; ++c) {
            for (std::uint32_t i = 0; i < SpeakerCorrectionDesign::kStages; ++i) {
                state_[c][i].setCoefficients(copy.channel[c].stages[i]);
                if (fresh) state_[c][i].clear();
            }
            // A changed delay starts from silence rather than from a history it never had.
            if (fresh || copy.channel[c].delay != current_.channel[c].delay) std::memset(ring_[c], 0, sizeof(ring_[c]));
        }
        current_ = copy;
        seen_ = seq;
    }

    std::atomic<std::uint32_t> sequence_{0};
    std::uint32_t seen_ = 0;
    SpeakerCorrectionDesign pending_, current_;
    Biquad state_[SpeakerCorrectionDesign::kChannels][SpeakerCorrectionDesign::kStages];
    float ring_[SpeakerCorrectionDesign::kChannels][kRing]{};
    std::uint32_t write_[SpeakerCorrectionDesign::kChannels]{};
};

}  // namespace mspatial::core
