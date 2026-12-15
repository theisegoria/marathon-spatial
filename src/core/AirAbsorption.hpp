// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "Dsp.hpp"
#include "Fft.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
namespace mspatial::core {
// Immutable minimum-phase ISO attenuation bank. Construct only on the control thread.
class AirAbsorptionBank {
  public:
    static constexpr unsigned taps = 256, maximumMetres = 256;
    AirAbsorptionBank(float rate, float temperature, float humidity) : kernels_((maximumMetres + 1) * taps) {
        constexpr unsigned size = 2048, bins = size / 2;
        RealFft fft(size);
        std::vector<float> re(bins), im(bins), cepstrum(size), impulse(size);
        for (unsigned distance = 0; distance <= maximumMetres; ++distance) {
            if (!distance) {
                kernels_[0] = 1;
                continue;
            }
            const auto logarithm = [&](unsigned bin) {
                const double attenuation =
                    airAttenuationDbPerMetre(double(bin) * rate / size, temperature, humidity) * distance;
                return float(-std::min(attenuation, 120.0) * std::log(10.0) / 20);
            };
            re[0] = logarithm(0);
            im[0] = logarithm(bins);
            for (unsigned k = 1; k < bins; ++k) {
                re[k] = logarithm(k);
                im[k] = 0;
            }
            fft.inverse(re.data(), im.data(), cepstrum.data());
            cepstrum[0] /= size;
            cepstrum[bins] /= size;
            for (unsigned n = 1; n < bins; ++n)
                cepstrum[n] *= 2.f / size;
            std::fill(cepstrum.begin() + bins + 1, cepstrum.end(), 0);
            fft.forward(cepstrum.data(), re.data(), im.data());
            re[0] = std::exp(.5f * re[0]);
            im[0] = std::exp(.5f * im[0]);
            for (unsigned k = 1; k < bins; ++k) {
                const float amplitude = std::exp(.5f * re[k]), phase = .5f * im[k];
                re[k] = amplitude * std::cos(phase);
                im[k] = amplitude * std::sin(phase);
            }
            fft.inverse(re.data(), im.data(), impulse.data());
            for (unsigned n = 0; n < taps; ++n) {
                const float fade = n < taps - 32 ? 1 : .5f + .5f * std::cos(float(M_PI) * (n - (taps - 32) + 1) / 32);
                kernels_[distance * taps + n] = impulse[n] / size * fade;
            }
        }
    }
    void coefficients(float metres, float *output) const noexcept {
        metres = std::clamp(metres, 0.f, float(maximumMetres));
        const unsigned low = unsigned(metres), high = std::min(low + 1, maximumMetres);
        const float fraction = metres - low;
        for (unsigned k = 0; k < taps; ++k)
            output[k] = kernels_[low * taps + k] + fraction * (kernels_[high * taps + k] - kernels_[low * taps + k]);
    }

  private:
    std::vector<float> kernels_;
};
// Inline fixed storage: no allocation, locks or coefficient design on the render thread.
struct AirAbsorptionState {
    std::array<float, AirAbsorptionBank::taps> history{}, previous{};
    unsigned cursor{};
    bool ready{};
    void reset() noexcept {
        history.fill(0);
        previous.fill(0);
        cursor = 0;
        ready = false;
    }
    void process(const AirAbsorptionBank &bank, float metres, float *samples, unsigned frames) noexcept {
        std::array<float, AirAbsorptionBank::taps> target{};
        bank.coefficients(metres, target.data());
        if (!ready) {
            previous = target;
            ready = true;
        }
        for (unsigned n = 0; n < frames; ++n) {
            history[cursor] = samples[n];
            const float fraction = float(n + 1) / frames;
            float sum = 0;
            for (unsigned k = 0; k < AirAbsorptionBank::taps; ++k)
                sum += history[(cursor - k) & (AirAbsorptionBank::taps - 1)] *
                       (previous[k] + fraction * (target[k] - previous[k]));
            samples[n] = sum;
            cursor = (cursor + 1) & (AirAbsorptionBank::taps - 1);
        }
        previous = target;
    }
};
} // namespace mspatial::core
