// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "Dsp.hpp"
#include "Fft.hpp"
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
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
//
// The FIR runs over contiguous memory: line holds the last taps - 1 inputs, oldest first, then one chunk of new input. Over a call the
// coefficients glide linearly from the previous distance's kernel to this one's. The filter is linear in its coefficients, so that glide
// is exactly the previous kernel's output faded into the new kernel's, y = (1 - f) FIR(previous) + f FIR(target), f = (n + 1) / frames:
// two plain FIRs while the distance changes, one while it holds. Each output sums its taps in tap order with fused multiply-adds in
// both the vector and the scalar paths, so the result does not depend on how the input is chunked.
struct AirAbsorptionState {
    static constexpr unsigned taps = AirAbsorptionBank::taps, chunk = 256;
    std::array<float, taps - 1 + chunk> line{};
    std::array<float, taps> previous{}, target{};
    float previousMetres{}, targetMetres{-1};
    bool ready{};
    void reset() noexcept {
        line.fill(0);
        previous.fill(0);
        target.fill(0);
        previousMetres = 0;
        targetMetres = -1;
        ready = false;
    }
    // y[n] = sum over k of h[k] x[n - k]; x[-(taps - 1)] onwards is readable.
    static void fir(const float *h, const float *x, float *y, unsigned frames) noexcept {
        unsigned n = 0;
#if defined(__ARM_NEON)
        for (; n + 16 <= frames; n += 16) {
            float32x4_t a0 = vdupq_n_f32(0), a1 = a0, a2 = a0, a3 = a0;
            const float *in = x + n;
            for (unsigned k = 0; k < taps; ++k) {
                const float32x4_t c = vdupq_n_f32(h[k]);
                const float *p = in - k;
                a0 = vfmaq_f32(a0, c, vld1q_f32(p));
                a1 = vfmaq_f32(a1, c, vld1q_f32(p + 4));
                a2 = vfmaq_f32(a2, c, vld1q_f32(p + 8));
                a3 = vfmaq_f32(a3, c, vld1q_f32(p + 12));
            }
            vst1q_f32(y + n, a0);
            vst1q_f32(y + n + 4, a1);
            vst1q_f32(y + n + 8, a2);
            vst1q_f32(y + n + 12, a3);
        }
#endif
        for (; n < frames; ++n) {
            const float *in = x + n;
            float a = 0;
            for (unsigned k = 0; k < taps; ++k)
                a = std::fma(h[k], *(in - k), a);
            y[n] = a;
        }
    }
    void process(const AirAbsorptionBank &bank, float metres, float *samples, unsigned frames) noexcept {
        if (metres != targetMetres) {
            bank.coefficients(metres, target.data());
            targetMetres = metres;
        }
        if (!ready) {
            previous = target;
            previousMetres = metres;
            ready = true;
        }
        const bool gliding = previousMetres != metres;
        float *x = line.data() + (taps - 1);
        for (unsigned done = 0; done < frames;) {
            const unsigned n = std::min(chunk, frames - done);
            float *out = samples + done;
            std::copy_n(out, n, x);
            if (gliding) {
                std::array<float, chunk> older;
                fir(previous.data(), x, older.data(), n);
                fir(target.data(), x, out, n);
                for (unsigned i = 0; i < n; ++i) {
                    const float f = float(done + i + 1) / frames;
                    out[i] = older[i] + f * (out[i] - older[i]);
                }
            } else
                fir(target.data(), x, out, n);
            std::copy_n(line.data() + n, taps - 1, line.data()); // the last taps - 1 inputs to the front; the ranges overlap forward
            done += n;
        }
        previous = target;
        previousMetres = metres;
    }
};
} // namespace mspatial::core
