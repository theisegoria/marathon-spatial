// SPDX-License-Identifier: Apache-2.0
// Latency measurement by GCC-PHAT. See marathon_spatial_latency.h.
#include "marathon_spatial/marathon_spatial_latency.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

#include "Fft.hpp"

extern "C" ms_status ms_latency_chirp(float rate, float low, float high, uint32_t frames, float* out) {
    if (!out || !(rate >= 8000.0f) || !(low > 0.0f) || !(high > low) || !(high < rate * 0.5f) || frames < 64) return MS_ERR_INVALID_ARGUMENT;
    const double T = double(frames) / rate, k = std::log(double(high) / low);
    const auto fade = std::max<uint32_t>(1, uint32_t(0.005 * rate));
    for (uint32_t n = 0; n < frames; ++n) {
        const double t = double(n) / rate;
        const double phase = 2.0 * M_PI * low * T / k * (std::exp(t / T * k) - 1.0);
        double g = 0.5;
        if (n < fade) g *= 0.5 - 0.5 * std::cos(M_PI * n / fade);
        if (frames - 1 - n < fade) g *= 0.5 - 0.5 * std::cos(M_PI * (frames - 1 - n) / fade);
        out[n] = float(g * std::sin(phase));
    }
    return MS_OK;
}

extern "C" ms_status ms_latency_estimate(const float* ref, uint32_t refFrames, const float* rec, uint32_t recFrames, float rate, float maxSeconds,
                                         float* seconds, float* confidence) {
    if (!ref || !rec || !seconds || !confidence || refFrames == 0 || !(rate > 0.0f) || !(maxSeconds > 0.0f)) return MS_ERR_INVALID_ARGUMENT;
    *seconds = 0.0f;
    *confidence = 0.0f;
    if (recFrames < refFrames) return MS_ERR_NOT_FOUND;
    const uint32_t maxLag = std::min<uint32_t>(recFrames - 1, uint32_t(maxSeconds * rate));
    uint32_t N = 1;
    while (N < recFrames + refFrames) N <<= 1;
    mspatial::core::RealFft fft(N);
    std::vector<float> a(N, 0.0f), b(N, 0.0f), ar(N / 2), ai(N / 2), br(N / 2), bi(N / 2);
    std::copy(ref, ref + refFrames, a.begin());
    std::copy(rec, rec + recFrames, b.begin());
    double energy = 0.0;
    for (uint32_t n = 0; n < recFrames; ++n) energy += double(rec[n]) * rec[n];
    if (energy < 1e-12) return MS_ERR_NOT_FOUND;
    fft.forward(a.data(), ar.data(), ai.data());
    fft.forward(b.data(), br.data(), bi.data());
    // Cross-spectrum B conj(A), each bin brought to unit magnitude: only the phase, which carries the delay, is left.
    std::vector<float> cr(N / 2), ci(N / 2);
    const auto whiten = [](double re, double im, float& outRe, float& outIm) {
        const double m = std::hypot(re, im);
        outRe = m > 1e-20 ? float(re / m) : 0.0f;
        outIm = m > 1e-20 ? float(im / m) : 0.0f;
    };
    float dc = 0.0f, nyquist = 0.0f, unused = 0.0f;
    whiten(double(br[0]) * ar[0], 0.0, dc, unused);
    whiten(double(bi[0]) * ai[0], 0.0, nyquist, unused);
    cr[0] = dc;
    ci[0] = nyquist;
    for (uint32_t k = 1; k < N / 2; ++k) {
        const std::complex<double> x(br[k], bi[k]), y(ar[k], -ai[k]);
        const std::complex<double> p = x * y;
        whiten(p.real(), p.imag(), cr[k], ci[k]);
    }
    std::vector<float> corr(N);
    fft.inverse(cr.data(), ci.data(), corr.data());
    uint32_t best = 0;
    float top = -1e30f;
    for (uint32_t lag = 0; lag <= maxLag; ++lag)
        if (corr[lag] > top) { top = corr[lag]; best = lag; }
    // The runner-up away from the peak (beyond 1 ms), for confidence.
    const uint32_t guard = std::max<uint32_t>(2, uint32_t(0.001f * rate));
    float second = 1e-9f;
    for (uint32_t lag = 0; lag <= maxLag; ++lag)
        if ((lag + guard < best || lag > best + guard) && corr[lag] > second) second = corr[lag];
    // Sub-sample by a parabola through the peak and its neighbours.
    double offset = 0.0;
    if (best > 0 && best < maxLag) {
        const double l = corr[best - 1], c = corr[best], r = corr[best + 1], d = l - 2 * c + r;
        if (std::fabs(d) > 1e-20) offset = std::clamp(0.5 * (l - r) / d, -0.5, 0.5);
    }
    *seconds = float((best + offset) / rate);
    *confidence = top / second;
    return MS_OK;
}
