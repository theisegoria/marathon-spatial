// SPDX-License-Identifier: Apache-2.0
// Audio to two-hand vibration. See marathon_spatial_haptics.h for what it does and the thread rules.
#pragma once
#include <array>
#include <atomic>
#include <cstdint>

#include "marathon_spatial/marathon_spatial_haptics.h"

namespace mspatial::haptics {

// Direct form II transposed, in double: a 20 Hz corner at 48 kHz loses too much in float.
struct Biquad {
    double b0{1}, b1{}, b2{}, a1{}, a2{}, z1{}, z2{};
    double run(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
    void coefficients(const Biquad& c) noexcept { b0 = c.b0; b1 = c.b1; b2 = c.b2; a1 = c.a1; a2 = c.a2; }
    void clear() noexcept { z1 = z2 = 0; }
};

ms_audio_haptics_params sanitised(const ms_audio_haptics_params& params, double rate) noexcept;

class AudioHaptics {
public:
    AudioHaptics(double rate, const ms_audio_haptics_params& params) noexcept;
    void setParams(const ms_audio_haptics_params& params) noexcept;       // control thread
    void setDirection(float pan, float amount) noexcept;                  // control thread
    void process(const float* input, std::uint32_t channels, std::uint32_t frames, float* left, float* right) noexcept;
    void reset() noexcept;
    void meter(ms_audio_haptics_meter& out) const noexcept;

private:
    static constexpr std::uint32_t kBands = MS_AUDIO_HAPTICS_BANDS;
    static constexpr std::uint32_t kClicks = 4;
    struct Click {
        double amplitude{}, decay{}, phase{}, step{};
        bool active{};
    };

    void design() noexcept;

    double rate_;
    // A sequence lock: the control thread makes the count odd, writes, and makes it even. The render thread copies only a
    // settled value, and otherwise keeps what it has for one more block.
    std::atomic<std::uint32_t> sequence_{0};
    ms_audio_haptics_params pending_{};
    std::uint32_t seen_{0};
    ms_audio_haptics_params params_{};
    std::atomic<float> directionPan_{0}, directionAmount_{0};

    std::array<Biquad, 1> bodyHigh_{};
    std::array<Biquad, 2> bodyLow_{}, upper_{};
    std::array<std::array<Biquad, 2>, 2> split_{};  // 4th-order low-pass at each band edge; the band above is the remainder
    std::array<Biquad, 2> equaliser_{};  // one per hand
    std::array<double, kBands> envelope_{}, logCarrier_{};
    double phase_{}, carrierLog_{}, pitchRate_{}, duck_{1}, duckRate_{};
    double bodyEnvelope_{}, fast_{}, slow_{};
    double levelLeft_{}, levelRight_{}, pan_{};
    double attack_{}, release_{}, bodyAttack_{}, bodyRelease_{};
    double fastAttack_{}, fastRelease_{}, slowAttack_{}, slowRelease_{}, balanceRate_{}, panRate_{};
    double gate_{}, ratio_{};
    bool equalise_{};

    // Onset: wait for the rise, measure its peak and brightness for a moment, then fire one burst.
    std::uint32_t measuring_{}, refractory_{}, measureFrames_{}, refractoryFrames_{};
    double measuredPeak_{}, measuredBody_{}, measuredUpper_{};
    std::array<Click, kClicks> clicks_{};
    std::uint32_t nextClick_{};

    std::atomic<float> meterBody_{0}, meterTransient_{0}, meterLeft_{0}, meterRight_{0}, meterPan_{0};
    std::array<std::atomic<float>, kBands> meterBand_{};
    std::atomic<std::uint32_t> onsets_{0};
};

}  // namespace mspatial::haptics
