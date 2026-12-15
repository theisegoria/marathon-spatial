// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>
namespace mspatial::core {
// Causal, windowed-sinc streaming converter. All storage and phase kernels are built off the audio thread.
class OutputResampler {
    static constexpr int taps = 256, phases = 1024, ringSize = 2048;
    double ratio_{1}, position_{-taps / 2.0};
    std::int64_t written_{};
    unsigned channels_{};
    std::vector<float> kernels_, ring_;
public:
    void configure(double inputRate, double outputRate, unsigned channels) {
        ratio_ = inputRate / outputRate; channels_ = channels; position_ = -taps / 2.0; written_ = 0;
        ring_.assign(channels * ringSize, 0); kernels_.resize(phases * taps);
        const double cutoff = .94 * std::min(1.0, 1.0 / ratio_);
        constexpr double pi = 3.14159265358979323846;
        for (int p = 0; p < phases; ++p) {
            double sum = 0;
            for (int k = 0; k < taps; ++k) {
                const double x = k - (taps / 2 - 1) - double(p) / phases;
                const double w = .42 + .5 * std::cos(pi * x / (taps / 2)) + .08 * std::cos(2 * pi * x / (taps / 2));
                const double v = (std::abs(x) < 1e-12 ? cutoff : std::sin(pi * cutoff * x) / (pi * x)) * w;
                kernels_[p * taps + k] = float(v); sum += v;
            }
            for (int k = 0; k < taps; ++k) kernels_[p * taps + k] /= float(sum);
        }
    }
    unsigned delayInputFrames() const { return taps / 2; }
    template<class Render> void process(float* const* destination, unsigned frames, float* const* scratch, Render render) {
        for (unsigned n = 0; n < frames; ++n) {
            const auto base = static_cast<std::int64_t>(std::floor(position_));
            auto needed = base + taps / 2;
            // Pull a block at once. Repeated addition gives the same phase at every chunk boundary.
            // Only read ahead within this callback so pose timing and source position stay accurate.
            if (written_ <= needed) {
                double cursor = position_;
                for (unsigned ahead = n + 1; ahead < frames; ++ahead) {
                    cursor += ratio_;
                    const auto end = static_cast<std::int64_t>(std::floor(cursor)) + taps / 2;
                    if (end >= written_ + 256) break;
                    needed = end;
                }
            }
            while (written_ <= needed) {
                const unsigned count = unsigned(std::min<std::int64_t>(256, needed - written_ + 1));
                render(count);
                for (unsigned c = 0; c < channels_; ++c)
                    for (unsigned j = 0; j < count; ++j) ring_[c * ringSize + (written_ + j) % ringSize] = scratch[c][j];
                written_ += count;
            }
            const int phase = std::min(phases - 1, int((position_ - base) * phases));
            for (unsigned c = 0; c < channels_; ++c) {
                double sum = 0;
                for (int k = 0; k < taps; ++k) {
                    const auto index = base + k - (taps / 2 - 1);
                    if (index >= 0 && index < written_ && written_ - index <= ringSize)
                        sum += ring_[c * ringSize + index % ringSize] * kernels_[phase * taps + k];
                }
                destination[c][n] = float(sum);
            }
            position_ += ratio_;
        }
    }
};
}
