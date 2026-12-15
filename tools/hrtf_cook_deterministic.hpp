// SPDX-License-Identifier: Apache-2.0
// Force-include ONLY when compiling the offline cook implementation, never the
// runtime core.
#pragma once
#include <cstddef>
#include <dispatch/dispatch.h>
// A single caller owns floating-point state and Accelerate setup during a cook.
// Runtime source remains parallel; this policy only affects the standalone
// cooker.
inline void ms_cook_serial_apply(std::size_t count, dispatch_queue_t, void (^work)(std::size_t)) {
    for (std::size_t i = 0; i < count; ++i) work(i);
}
#define dispatch_apply ms_cook_serial_apply

#include <Accelerate/Accelerate.h>
#include <cmath>
#include <complex>
#include <vector>
// Accelerate is intentionally excluded from cook arithmetic: its implementation
// may select different reductions with alignment, OS or hardware. Match its
// real FFT packing and scale with an ordered radix-2 transform, using double
// intermediates.
struct MSCookFFTSetup {
    unsigned log2;
};
inline FFTSetup ms_cook_fft_create(vDSP_Length log2, FFTRadix) {
    return reinterpret_cast<FFTSetup>(new MSCookFFTSetup{static_cast<unsigned>(log2)});
}
inline void ms_cook_fft_destroy(FFTSetup setup) { delete reinterpret_cast<MSCookFFTSetup *>(setup); }
inline void ms_cook_ctoz(const DSPComplex *input, vDSP_Stride, DSPSplitComplex *out, vDSP_Stride, vDSP_Length count) {
    const auto *samples = reinterpret_cast<const float *>(input);
    for (size_t i = 0; i < count; i++) {
        out->realp[i] = samples[2 * i];
        out->imagp[i] = samples[2 * i + 1];
    }
}
inline void ms_cook_ztoc(const DSPSplitComplex *input, vDSP_Stride, DSPComplex *out, vDSP_Stride, vDSP_Length count) {
    auto *samples = reinterpret_cast<float *>(out);
    for (size_t i = 0; i < count; i++) {
        samples[2 * i] = input->realp[i];
        samples[2 * i + 1] = input->imagp[i];
    }
}
inline void ms_cook_fft(FFTSetup, DSPSplitComplex *split, vDSP_Stride, vDSP_Length log2, FFTDirection direction) {
    const size_t n = size_t(1) << log2;
    std::vector<std::complex<double>> values(n);
    const bool forward = direction == kFFTDirection_Forward;
    if (forward) {
        for (size_t i = 0; i < n / 2; i++) {
            values[i * 2] = split->realp[i];
            values[i * 2 + 1] = split->imagp[i];
        }
    } else {
        values[0] = split->realp[0];
        values[n / 2] = split->imagp[0];
        for (size_t i = 1; i < n / 2; i++) {
            values[i] = {split->realp[i], split->imagp[i]};
            values[n - i] = std::conj(values[i]);
        }
    }
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(values[i], values[j]);
    }
    for (size_t length = 2; length <= n; length *= 2) {
        const double angle = (forward ? -1 : 1) * 6.283185307179586476925286766559 / length;
        const std::complex<double> step(std::cos(angle), std::sin(angle));
        for (size_t start = 0; start < n; start += length) {
            std::complex<double> rotation(1, 0);
            for (size_t j = 0; j < length / 2; j++) {
                const auto a = values[start + j], b = values[start + j + length / 2] * rotation;
                values[start + j] = a + b;
                values[start + j + length / 2] = a - b;
                rotation *= step;
            }
        }
    }
    if (forward) {
        split->realp[0] = float(2 * values[0].real());
        split->imagp[0] = float(2 * values[n / 2].real());
        for (size_t i = 1; i < n / 2; i++) {
            split->realp[i] = float(2 * values[i].real());
            split->imagp[i] = float(2 * values[i].imag());
        }
    } else {
        for (size_t i = 0; i < n / 2; i++) {
            split->realp[i] = float(values[i * 2].real());
            split->imagp[i] = float(values[i * 2 + 1].real());
        }
    }
}
#define vDSP_create_fftsetup ms_cook_fft_create
#define vDSP_destroy_fftsetup ms_cook_fft_destroy
#define vDSP_ctoz ms_cook_ctoz
#define vDSP_ztoc ms_cook_ztoc
#define vDSP_fft_zrip ms_cook_fft
