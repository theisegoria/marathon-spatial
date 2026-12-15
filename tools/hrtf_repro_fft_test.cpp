// SPDX-License-Identifier: Apache-2.0
#include <Accelerate/Accelerate.h>
static auto systemCreate = &vDSP_create_fftsetup;
static auto systemDestroy = &vDSP_destroy_fftsetup;
static auto systemTransform = &vDSP_fft_zrip;
#include "hrtf_cook_deterministic.hpp"
#include <algorithm>
#include <iostream>
int main() {
    for (unsigned log2 : {8u, 11u}) {
        const size_t n = size_t(1) << log2;
        std::vector<float> input(n), re(n / 2), im(n / 2), refRe(n / 2), refIm(n / 2), output(n);
        for (size_t i = 0; i < n; i++) input[i] = float(std::sin(.017 * i) + .2 * std::cos(.117 * i));
        DSPSplitComplex test{re.data(), im.data()}, reference{refRe.data(), refIm.data()};
        ms_cook_ctoz(reinterpret_cast<DSPComplex *>(input.data()), 2, &test, 1, n / 2);
        refRe = re;
        refIm = im;
        auto setup = systemCreate(log2, kFFTRadix2);
        systemTransform(setup, &reference, 1, log2, kFFTDirection_Forward);
        ms_cook_fft(nullptr, &test, 1, log2, kFFTDirection_Forward);
        float error = 0, peak = 0;
        for (size_t i = 0; i < n / 2; i++) {
            error = std::max({error, std::abs(re[i] - refRe[i]), std::abs(im[i] - refIm[i])});
            peak = std::max({peak, std::abs(refRe[i]), std::abs(refIm[i])});
        }
        if (error / std::max(1.f, peak) > 1e-5f) return 1;
        ms_cook_fft(nullptr, &test, 1, log2, kFFTDirection_Inverse);
        ms_cook_ztoc(&test, 1, reinterpret_cast<DSPComplex *>(output.data()), 2, n / 2);
        for (size_t i = 0; i < n; i++)
            if (std::abs(output[i] / (2 * n) - input[i]) > 1e-5f) return 2;
        systemDestroy(setup);
    }
    std::cout << "PASS: offline FFT agrees with Accelerate and reconstructs its "
                 "input\n";
}
