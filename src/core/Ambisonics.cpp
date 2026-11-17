// SPDX-License-Identifier: Apache-2.0
#define ACCELERATE_NEW_LAPACK
#include "Ambisonics.hpp"

#include <dispatch/dispatch.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <vector>

#include "Fft.hpp"
#include "hrtf/HrtfSet.hpp"

namespace mspatial::core {

namespace {

struct Sn3dTable {
    double norm[kMaxOrder + 1][kMaxOrder + 1];
    Sn3dTable() {
        for (std::uint32_t l = 0; l <= kMaxOrder; ++l)
            for (std::uint32_t m = 0; m <= l; ++m) {
                double ratio = 1.0;
                for (std::uint32_t k = l - m + 1; k <= l + m; ++k) ratio /= static_cast<double>(k);
                norm[l][m] = std::sqrt((m == 0 ? 1.0 : 2.0) * ratio);
            }
    }
};
const Sn3dTable gSn3d;

}  // namespace

void encodeDirection(Vec3 d, std::uint32_t order, float* gains) noexcept {
    const double x = d.x, y = d.y, z = d.z;
    double c = 1.0, s = 0.0;       // cos^m(el) cos(m az), cos^m(el) sin(m az)
    double pmm = 1.0;              // Double factorial (2m - 1)!!
    for (std::uint32_t m = 0; m <= order; ++m) {
        double p0 = pmm;
        double p1 = 0.0;
        for (std::uint32_t l = m; l <= order; ++l) {
            const double value = gSn3d.norm[l][m] * p0;
            if (m == 0) {
                gains[l * l + l] = static_cast<float>(value);
            } else {
                gains[l * l + l + m] = static_cast<float>(value * c);
                gains[l * l + l - m] = static_cast<float>(value * s);
            }
            const double next = l == m ? z * (2.0 * m + 1.0) * p0
                                       : (z * (2.0 * l + 1.0) * p0 - (l + m) * p1) / static_cast<double>(l + 1 - m);
            p1 = p0;
            p0 = next;
        }
        const double cc = c * x - s * y;
        s = s * x + c * y;
        c = cc;
        pmm *= 2.0 * m + 1.0;
    }
}

ShRotation::ShRotation() {
    const int L = static_cast<int>(kMaxOrder);
    table_.reset((kMaxOrder + 1ull) * (2 * kMaxOrder + 1) * (2 * kMaxOrder + 1));
    for (int l = 1; l <= L; ++l)
        for (int a = -l; a <= l; ++a)
            for (int b = -l; b <= l; ++b) {
                const double d = a == 0 ? 1.0 : 0.0;
                const double denominator = std::abs(b) == l ? 2.0 * l * (2.0 * l - 1.0) : static_cast<double>(l * l - b * b);
                const int aa = std::abs(a);
                table_[index(l, a, b)] = {std::sqrt((l * l - a * a) / denominator),
                                          0.5 * std::sqrt((1.0 + d) * (l + aa - 1) * (l + aa) / denominator) * (1.0 - 2.0 * d),
                                          -0.5 * std::sqrt(std::max(0, (l - aa - 1) * (l - aa)) / denominator) * (1.0 - d)};
            }
}

void ShRotation::compute(const float m3[9], std::uint32_t order, float* out) const noexcept {
    // Degree 1 is the rotation itself in the channel order Y, Z, X.
    static constexpr int kAxis[3] = {1, 2, 0};
    double r1[3][3];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) r1[i][j] = m3[kAxis[i] * 3 + kAxis[j]];
    const auto R = [&](int i, int j) { return r1[i + 1][j + 1]; };
    double blocks[kMaxOrder + 1][(2 * kMaxOrder + 1) * (2 * kMaxOrder + 1)];
    const auto M = [&](int l, int a, int b) -> double& { return blocks[l][(a + l) * (2 * l + 1) + (b + l)]; };
    M(0, 0, 0) = 1.0;
    for (int a = -1; a <= 1; ++a)
        for (int b = -1; b <= 1; ++b) M(1, a, b) = R(a, b);
    for (int l = 2; l <= static_cast<int>(order); ++l) {
        const auto P = [&](int i, int a, int b) {
            if (b == l) return R(i, 1) * M(l - 1, a, l - 1) - R(i, -1) * M(l - 1, a, -l + 1);
            if (b == -l) return R(i, 1) * M(l - 1, a, -l + 1) + R(i, -1) * M(l - 1, a, l - 1);
            return R(i, 0) * M(l - 1, a, b);
        };
        for (int a = -l; a <= l; ++a)
            for (int b = -l; b <= l; ++b) {
                const Coefficients& c = table_[index(l, a, b)];
                double sum = 0.0;
                if (c.u != 0.0) sum += c.u * P(0, a, b);
                if (c.v != 0.0) {
                    double v;
                    if (a == 0) v = P(1, 1, b) + P(-1, -1, b);
                    else if (a > 0) v = P(1, a - 1, b) * (a == 1 ? M_SQRT2 : 1.0) - P(-1, -a + 1, b) * (a == 1 ? 0.0 : 1.0);
                    else v = P(1, a + 1, b) * (a == -1 ? 0.0 : 1.0) + P(-1, -a - 1, b) * (a == -1 ? M_SQRT2 : 1.0);
                    sum += c.v * v;
                }
                if (c.w != 0.0) {
                    const double w = a > 0 ? P(1, a + 1, b) + P(-1, -a - 1, b) : P(1, a - 1, b) - P(-1, -a + 1, b);
                    sum += c.w * w;
                }
                M(l, a, b) = sum;
            }
    }
    std::size_t cursor = 0;
    for (int l = 0; l <= static_cast<int>(order); ++l)
        for (int a = -l; a <= l; ++a)
            for (int b = -l; b <= l; ++b) out[cursor++] = static_cast<float>(M(l, a, b));
}

namespace {

using cd = std::complex<double>;

// 2 x 2 complex matrices for the diffuse-field covariance constraint.
struct M2 {
    cd a[2][2]{};
};
M2 multiply(const M2& x, const M2& y) {
    M2 r;
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) r.a[i][j] = x.a[i][0] * y.a[0][j] + x.a[i][1] * y.a[1][j];
    return r;
}
M2 adjoint(const M2& x) {
    M2 r;
    for (int i = 0; i < 2; ++i)
        for (int j = 0; j < 2; ++j) r.a[i][j] = std::conj(x.a[j][i]);
    return r;
}
M2 inverse(const M2& x) {
    const cd det = x.a[0][0] * x.a[1][1] - x.a[0][1] * x.a[1][0];
    M2 r;
    r.a[0][0] = x.a[1][1] / det;
    r.a[1][1] = x.a[0][0] / det;
    r.a[0][1] = -x.a[0][1] / det;
    r.a[1][0] = -x.a[1][0] / det;
    return r;
}
// Lower Cholesky factor of a Hermitian positive definite matrix.
M2 cholesky(const M2& c) {
    M2 k;
    const double a = std::sqrt(std::max(c.a[0][0].real(), 1e-30));
    const cd b = c.a[1][0] / a;
    k.a[0][0] = a;
    k.a[1][0] = b;
    k.a[1][1] = std::sqrt(std::max(c.a[1][1].real() - std::norm(b), 1e-30 + 1e-12 * c.a[1][1].real()));
    return k;
}
// Square root of a 2 x 2 Hermitian positive semidefinite matrix, in closed form.
M2 sqrtPsd(const M2& z) {
    const double det = std::max(0.0, (z.a[0][0] * z.a[1][1] - z.a[0][1] * z.a[1][0]).real());
    const double s = std::sqrt(det);
    const double t = std::sqrt(std::max(z.a[0][0].real() + z.a[1][1].real() + 2.0 * s, 1e-30));
    M2 r = z;
    r.a[0][0] += s;
    r.a[1][1] += s;
    for (auto& row : r.a)
        for (cd& v : row) v /= t;
    return r;
}

// The mixing matrix M with M^H achieved M = target that stays closest to identity (Vilkamo, Baeckstroem and Kuntz 2013), as
// Zaunschirm, Schoerkhuber and Hoeldrich (2018) use it for the diffuse-field covariance of a binaural decoder. Covariances
// here are C(i, j) = sum over directions of w conj(s_i) s_j, and the corrected ear filters are the old ones times M.
M2 covarianceMix(M2 achieved, M2 target) {
    const double ta = achieved.a[0][0].real() + achieved.a[1][1].real();
    const double tt = target.a[0][0].real() + target.a[1][1].real();
    for (int i = 0; i < 2; ++i) {
        achieved.a[i][i] += 1e-6 * ta;
        target.a[i][i] += 1e-9 * tt;
    }
    const M2 kAchieved = cholesky(achieved), kTarget = cholesky(target);
    // P maximising Re tr(P A), A = K_t^H K_a, is the unitary polar factor of B = A^H: B (B^H B)^{-1/2}.
    const M2 b = adjoint(multiply(adjoint(kTarget), kAchieved));
    const M2 p = multiply(b, inverse(sqrtPsd(multiply(adjoint(b), b))));
    return multiply(multiply(inverse(adjoint(kAchieved)), p), adjoint(kTarget));
}

}  // namespace

double magLsCutoffHz(std::uint32_t order, float headRadius) {
    // Where a truncated order stops holding the phase across the head, kept in the band where the interaural time difference
    // still matters (below about 1.5 kHz it dominates lateralisation; above 2 kHz it is no longer carried by phase).
    const double aliasing = static_cast<double>(order) * 343.0 / (2.0 * M_PI * headRadius);
    return std::clamp(aliasing, 1500.0, 2000.0);
}

std::unique_ptr<DecoderDesign> designDecoder(const hrtf::HrtfSet& set, std::uint32_t order, DecoderMethod method) {
    const std::uint32_t C = (order + 1) * (order + 1);
    const std::uint32_t Q = set.directions;
    if (Q < C) return nullptr;
    const int cInt = static_cast<int>(C), qInt = static_cast<int>(Q);

    // Enough length for filters plus spread delays, centred so a delay earlier than the mean stays causal.
    const auto spread = static_cast<std::uint32_t>(std::ceil(set.maxDelay));
    std::uint32_t N = 256;
    while (N < set.taps + 2 * spread + 32) N *= 2;
    const std::uint32_t bins = N / 2 + 1;

    auto design = std::make_unique<DecoderDesign>();
    design->order = order;
    design->channels = C;
    design->directions = Q;
    design->fftSize = N;
    design->bins = bins;
    design->method = method;

    double meanDelay = 0.0;
    for (std::size_t i = 0; i < Q * 2ull; ++i) meanDelay += set.delays[i];
    meanDelay /= Q * 2.0;
    const double shift = spread * 0.5 + 16.0;
    design->meanDelay = meanDelay;
    design->shift = shift;

    // The HRTFs as complex spectra with their delays restored: [ear][bin][direction].
    design->hRe.resize(static_cast<std::size_t>(Q) * bins * 2);
    design->hIm.resize(design->hRe.size());
    float* hReal = design->hRe.data();
    float* hImag = design->hIm.data();
    const hrtf::HrtfSet* owner = &set;
    dispatch_apply(Q, DISPATCH_APPLY_AUTO, ^(std::size_t d) {
        RealFft fft(N);
        std::vector<float> time(N), re(N / 2), im(N / 2);
        for (std::uint32_t ear = 0; ear < 2; ++ear) {
            std::fill(time.begin(), time.end(), 0.0f);
            const float* filter = owner->filters.data() + (d * 2 + ear) * owner->taps;
            std::copy(filter, filter + owner->taps, time.begin());
            fft.forward(time.data(), re.data(), im.data());
            const double tau = owner->delays[d * 2 + ear] - meanDelay + shift;
            for (std::uint32_t k = 0; k < bins; ++k) {
                const std::complex<double> x = k == 0 ? std::complex<double>(re[0] * 0.5, 0.0)
                                                      : k == N / 2 ? std::complex<double>(im[0] * 0.5, 0.0)
                                                                   : std::complex<double>(re[k] * 0.5, im[k] * 0.5);
                const std::complex<double> y = x * std::polar(1.0, -2.0 * M_PI * k * tau / N);
                const std::size_t at = ((ear * static_cast<std::size_t>(bins)) + k) * Q + d;
                hReal[at] = static_cast<float>(y.real());
                hImag[at] = static_cast<float>(y.imag());
            }
        }
    });

    // Y: direction by channel. Solve (Y^T W Y + lambda I) X = Y^T W, then X maps a field sampled at the directions to channels.
    std::vector<float>& Y = design->Y;  // Row major.
    Y.resize(static_cast<std::size_t>(Q) * C);
    std::vector<float> weighted(Y.size());
    for (std::uint32_t q = 0; q < Q; ++q) {
        const Vec3 head{set.dirs[q * 3ull], set.dirs[q * 3ull + 1], set.dirs[q * 3ull + 2]};
        encodeDirection(headToAmbisonic(head), order, Y.data() + static_cast<std::size_t>(q) * C);
        const float weight = set.quadrature[q] * static_cast<float>(Q);
        for (std::uint32_t c = 0; c < C; ++c) weighted[static_cast<std::size_t>(q) * C + c] = Y[static_cast<std::size_t>(q) * C + c] * weight;
    }
    std::vector<double> gram(static_cast<std::size_t>(C) * C, 0.0);
    {
        std::vector<float> floatGram(gram.size());
        cblas_sgemm(CblasRowMajor, CblasTrans, CblasNoTrans, cInt, cInt, qInt, 1.0f, weighted.data(), cInt, Y.data(), cInt, 0.0f, floatGram.data(), cInt);
        for (std::size_t i = 0; i < gram.size(); ++i) gram[i] = floatGram[i];
    }
    double trace = 0.0;
    for (std::uint32_t c = 0; c < C; ++c) trace += gram[c * (C + 1ull)];
    for (std::uint32_t c = 0; c < C; ++c) gram[c * (C + 1ull)] += 1e-4 * trace / C;
    std::vector<double> rhs(static_cast<std::size_t>(C) * Q);
    for (std::uint32_t q = 0; q < Q; ++q)
        for (std::uint32_t c = 0; c < C; ++c) rhs[static_cast<std::size_t>(q) * C + c] = weighted[static_cast<std::size_t>(q) * C + c];
    {
        char uplo = 'U';
        __LAPACK_int n = cInt, nrhs = qInt, lda = cInt, ldb = cInt, info = 0;
        dposv_(&uplo, &n, &nrhs, gram.data(), &lda, rhs.data(), &ldb, &info);
        if (info != 0) return nullptr;
    }
    std::vector<float> pinv(rhs.size());  // [direction][channel], i.e. X transposed: X(c, q) = pinv[q * C + c]
    for (std::size_t i = 0; i < rhs.size(); ++i) pinv[i] = static_cast<float>(rhs[i]);

    // Magnitude least squares above a cut-on (Schoerkhuber, Zaunschirm and Hoeldrich 2018). Below it the plain least-squares
    // solution keeps the interaural phase; above it only |H| is fitted, by alternating projections (Gerchberg and Saxton)
    // started from the phase the previous bin's solution produces, advanced by the common delay so the band keeps its place in
    // time. A raised-cosine half octave around the cut-on blends the complex target into the magnitude-only one.
    const double cutoffHz = magLsCutoffHz(order, set.headRadius);
    const double lowHz = cutoffHz * std::exp2(-0.25), highHz = cutoffHz * std::exp2(0.25);
    design->cutoffHz = method == DecoderMethod::LeastSquares ? 0.0 : cutoffHz;
    design->transitionLowHz = lowHz;
    design->transitionHighHz = highHz;
    const auto blendAt = [&](std::uint32_t k) -> double {
        if (method == DecoderMethod::LeastSquares || k == 0) return 0.0;
        const double f = k * static_cast<double>(set.sampleRate) / N;
        if (f <= lowHz) return 0.0;
        if (f >= highHz) return 1.0;
        const double t = std::log2(f / lowHz) / std::log2(highHz / lowHz);
        return 0.5 - 0.5 * std::cos(M_PI * t);
    };
    constexpr int kIterations = 8;
    // The diffuse-field covariance needs two ears' worth of channels to adjust coherence; order 0 has one channel.
    const bool covariance = method == DecoderMethod::MagLsCovariance && order >= 1;

    // cRe[ear][bin][channel]
    std::vector<float> cRe(static_cast<std::size_t>(bins) * C * 2), cIm(cRe.size());
    std::vector<float> synthRe(Q * 2ull), synthIm(Q * 2ull), targetRe(Q), targetIm(Q);
    const float stepRe = static_cast<float>(std::cos(2.0 * M_PI * shift / N)), stepIm = static_cast<float>(-std::sin(2.0 * M_PI * shift / N));
    for (std::uint32_t k = 0; k < bins; ++k) {
        const double blend = blendAt(k);
        for (std::uint32_t ear = 0; ear < 2; ++ear) {
            const float* re = design->hRe.data() + (static_cast<std::size_t>(ear) * bins + k) * Q;
            const float* im = design->hIm.data() + (static_cast<std::size_t>(ear) * bins + k) * Q;
            float* outRe = cRe.data() + (static_cast<std::size_t>(ear) * bins + k) * C;
            float* outIm = cIm.data() + (static_cast<std::size_t>(ear) * bins + k) * C;
            float* sRe = synthRe.data() + static_cast<std::size_t>(ear) * Q;
            float* sIm = synthIm.data() + static_cast<std::size_t>(ear) * Q;
            if (blend <= 0.0) {
                cblas_sgemv(CblasRowMajor, CblasTrans, qInt, cInt, 1.0f, pinv.data(), cInt, re, 1, 0.0f, outRe, 1);
                cblas_sgemv(CblasRowMajor, CblasTrans, qInt, cInt, 1.0f, pinv.data(), cInt, im, 1, 0.0f, outIm, 1);
            } else {
                // Start from the previous bin's solution, advanced by the common delay.
                const float* lastRe = outRe - C;
                const float* lastIm = outIm - C;
                for (std::uint32_t c = 0; c < C; ++c) {
                    const float r = lastRe[c] * stepRe - lastIm[c] * stepIm, i = lastRe[c] * stepIm + lastIm[c] * stepRe;
                    outRe[c] = r;
                    outIm[c] = i;
                }
                const float b = static_cast<float>(blend);
                for (int iteration = 0; iteration < kIterations; ++iteration) {
                    cblas_sgemv(CblasRowMajor, CblasNoTrans, qInt, cInt, 1.0f, Y.data(), cInt, outRe, 1, 0.0f, sRe, 1);
                    cblas_sgemv(CblasRowMajor, CblasNoTrans, qInt, cInt, 1.0f, Y.data(), cInt, outIm, 1, 0.0f, sIm, 1);
                    for (std::uint32_t q = 0; q < Q; ++q) {
                        const float magnitude = std::hypot(re[q], im[q]);
                        const float length = std::hypot(sRe[q], sIm[q]);
                        // A direction the solution has not reached yet takes the measured phase.
                        const float pr = length > 1e-12f ? sRe[q] / length : (magnitude > 0.0f ? re[q] / magnitude : 1.0f);
                        const float pi = length > 1e-12f ? sIm[q] / length : (magnitude > 0.0f ? im[q] / magnitude : 0.0f);
                        targetRe[q] = b * magnitude * pr + (1.0f - b) * re[q];
                        targetIm[q] = b * magnitude * pi + (1.0f - b) * im[q];
                    }
                    cblas_sgemv(CblasRowMajor, CblasTrans, qInt, cInt, 1.0f, pinv.data(), cInt, targetRe.data(), 1, 0.0f, outRe, 1);
                    cblas_sgemv(CblasRowMajor, CblasTrans, qInt, cInt, 1.0f, pinv.data(), cInt, targetIm.data(), 1, 0.0f, outIm, 1);
                }
            }
        }
        if (covariance && blend > 0.0) {
            // Diffuse-field covariance of the decode and of the set, both ears, at this bin.
            M2 achieved, target;
            for (std::uint32_t ear = 0; ear < 2; ++ear) {
                float* outRe = cRe.data() + (static_cast<std::size_t>(ear) * bins + k) * C;
                float* outIm = cIm.data() + (static_cast<std::size_t>(ear) * bins + k) * C;
                cblas_sgemv(CblasRowMajor, CblasNoTrans, qInt, cInt, 1.0f, Y.data(), cInt, outRe, 1, 0.0f, synthRe.data() + static_cast<std::size_t>(ear) * Q, 1);
                cblas_sgemv(CblasRowMajor, CblasNoTrans, qInt, cInt, 1.0f, Y.data(), cInt, outIm, 1, 0.0f, synthIm.data() + static_cast<std::size_t>(ear) * Q, 1);
            }
            const float* hL = design->hRe.data() + static_cast<std::size_t>(k) * Q;
            const float* hLi = design->hIm.data() + static_cast<std::size_t>(k) * Q;
            const float* hR = design->hRe.data() + (static_cast<std::size_t>(bins) + k) * Q;
            const float* hRi = design->hIm.data() + (static_cast<std::size_t>(bins) + k) * Q;
            for (std::uint32_t q = 0; q < Q; ++q) {
                const double w = set.quadrature[q];
                const cd s[2] = {cd(synthRe[q], synthIm[q]), cd(synthRe[Q + q], synthIm[Q + q])};
                const cd h[2] = {cd(hL[q], hLi[q]), cd(hR[q], hRi[q])};
                for (int i = 0; i < 2; ++i)
                    for (int j = 0; j < 2; ++j) {
                        achieved.a[i][j] += w * std::conj(s[i]) * s[j];
                        target.a[i][j] += w * std::conj(h[i]) * h[j];
                    }
            }
            M2 mix = covarianceMix(achieved, target);
            // Faded in with the magnitude fit, so the band below the cut-on keeps the least-squares solution exactly.
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j) mix.a[i][j] = blend * mix.a[i][j] + (i == j ? 1.0 - blend : 0.0);
            float* lRe = cRe.data() + static_cast<std::size_t>(k) * C;
            float* lIm = cIm.data() + static_cast<std::size_t>(k) * C;
            float* rRe = cRe.data() + (static_cast<std::size_t>(bins) + k) * C;
            float* rIm = cIm.data() + (static_cast<std::size_t>(bins) + k) * C;
            for (std::uint32_t c = 0; c < C; ++c) {
                const cd l(lRe[c], lIm[c]), r(rRe[c], rIm[c]);
                const cd nl = l * mix.a[0][0] + r * mix.a[1][0];
                const cd nr = l * mix.a[0][1] + r * mix.a[1][1];
                lRe[c] = static_cast<float>(nl.real());
                lIm[c] = static_cast<float>(nl.imag());
                rRe[c] = static_cast<float>(nr.real());
                rIm[c] = static_cast<float>(nr.imag());
            }
        }
    }

    // Impulse responses, faded at the end.
    design->filters.resize(2ull * C * N);
    RealFft inverseFft(N);
    std::vector<float> re(N / 2), im(N / 2);
    for (std::uint32_t ear = 0; ear < 2; ++ear)
        for (std::uint32_t c = 0; c < C; ++c) {
            const float* inRe = cRe.data() + c + static_cast<std::size_t>(ear) * bins * C;
            const float* inIm = cIm.data() + c + static_cast<std::size_t>(ear) * bins * C;
            re[0] = inRe[0];
            im[0] = inRe[(N / 2) * C];
            for (std::uint32_t k = 1; k < N / 2; ++k) {
                re[k] = inRe[k * C];
                im[k] = inIm[k * C];
            }
            float* time = design->filters.data() + (static_cast<std::size_t>(ear) * C + c) * N;
            inverseFft.inverse(re.data(), im.data(), time);
            const float scale = 1.0f / static_cast<float>(N);
            const std::uint32_t fade = N / 16;
            for (std::uint32_t n = 0; n < N; ++n) {
                time[n] *= scale;
                if (n + fade >= N) {
                    const float t = static_cast<float>(N - n) / static_cast<float>(fade);
                    time[n] *= std::sin(0.5f * kPi * t) * std::sin(0.5f * kPi * t);
                }
            }
        }
    return design;
}

std::unique_ptr<AmbisonicDecoder> buildDecoder(const hrtf::HrtfSet& set, std::uint32_t order, std::uint32_t blockFrames, DecoderMethod method) {
    const std::unique_ptr<DecoderDesign> design = designDecoder(set, order, method);
    if (!design) return nullptr;
    const std::uint32_t C = design->channels, N = design->fftSize;
    auto decoder = std::make_unique<AmbisonicDecoder>();
    decoder->order = order;
    decoder->channels = C;
    decoder->blockFrames = blockFrames;
    decoder->partitions = (N + blockFrames - 1) / blockFrames;
    decoder->latencyFrames = static_cast<std::uint32_t>(std::lround(design->shift - design->meanDelay));
    decoder->method = method;
    const std::size_t total = 2ull * C * decoder->partitions * blockFrames;
    decoder->re.reset(total);
    decoder->im.reset(total);
    RealFft forward(blockFrames * 2);
    std::vector<float> padded(blockFrames * 2ull);
    for (std::uint32_t ear = 0; ear < 2; ++ear) {
        const float* filters = design->filters.data() + static_cast<std::size_t>(ear) * C * N;  // This ear's impulse responses.
        for (std::uint32_t c = 0; c < C; ++c) {
            const float* time = filters + static_cast<std::size_t>(c) * N;
            for (std::uint32_t p = 0; p < decoder->partitions; ++p) {
                std::fill(padded.begin(), padded.end(), 0.0f);
                const std::uint32_t begin = p * blockFrames;
                for (std::uint32_t n = 0; n < blockFrames && begin + n < N; ++n) padded[n] = time[begin + n];
                forward.forward(padded.data(), const_cast<float*>(decoder->spectrumRe(ear, c, p)), const_cast<float*>(decoder->spectrumIm(ear, c, p)));
            }
        }
        // The Gram matrix of whichever filters were designed, so source extent keeps its energy with every method.
        for (std::uint32_t a = 0; a < C; ++a)
            for (std::uint32_t b = 0; b < C; ++b) {
                double sum = 0.0;
                const float* x = filters + static_cast<std::size_t>(a) * N;
                const float* y = filters + static_cast<std::size_t>(b) * N;
                for (std::uint32_t n = 0; n < N; ++n) sum += static_cast<double>(x[n]) * y[n];
                decoder->gram[a * kMaxChannels + b] += static_cast<float>(sum);
            }
    }
    return decoder;
}

}  // namespace mspatial::core

namespace mspatial::hrtf {

std::shared_ptr<const core::AmbisonicDecoder> HrtfSet::decoder(std::uint32_t order, std::uint32_t blockFrames, core::DecoderMethod method) {
    const std::lock_guard<std::mutex> lock(decoderMutex_);
    for (const CachedDecoder& cached : decoders_)
        if (cached.order == order && cached.blockFrames == blockFrames && cached.method == method) return cached.decoder;
    std::shared_ptr<const core::AmbisonicDecoder> built = core::buildDecoder(*this, order, blockFrames, method);
    if (built) decoders_.push_back({order, blockFrames, method, built});
    return built;
}

}  // namespace mspatial::hrtf
