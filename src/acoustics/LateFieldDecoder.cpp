#include "acoustics/LateFieldDecoder.hpp"
#include "core/Ambisonics.hpp"
#include "hrtf/HrtfSet.hpp"
#include <cmath>
#include <complex>
namespace mspatial::acoustics {
namespace {
using C = std::complex<double>;
struct Matrix {
    C a{}, b{}, c{}, d{};
};
Matrix multiply(Matrix x, Matrix y) {
    return {x.a * y.a + x.b * y.c, x.a * y.b + x.b * y.d, x.c * y.a + x.d * y.c, x.c * y.b + x.d * y.d};
}
Matrix root(Matrix x) {
    const double det = std::max(0., (x.a * x.d - x.b * x.c).real());
    const double s = std::sqrt(det), t = std::sqrt(std::max(1e-24, (x.a + x.d).real() + 2 * s));
    return {(x.a + s) / t, x.b / t, x.c / t, (x.d + s) / t};
}
Matrix inverse(Matrix x) {
    const C det = x.a * x.d - x.b * x.c;
    return {x.d / det, -x.b / det, -x.c / det, x.a / det};
}
} // namespace
bool LateFieldDecoder::prepare(const ms_hrtf *hrtf, float sampleRate) {
    if (!hrtf)
        return false;
    const auto &set = *reinterpret_cast<const hrtf::HrtfSet *>(hrtf);
    if (std::abs(set.sampleRate - sampleRate) > .1f)
        return false;
    auto design = core::designDecoder(set, 1, core::DecoderMethod::MagLs);
    if (!design)
        return false;
    const unsigned N = design->fftSize, B = N / 2 + 1;
    core::RealFft fft(N);
    std::vector<C> spectra(8 * B);
    std::vector<float> re(N / 2), im(N / 2), time(N);
    for (unsigned e = 0; e < 2; ++e)
        for (unsigned c = 0; c < 4; ++c) {
            const unsigned i = e * 4 + c;
            fft.forward(design->filters.data() + i * N, re.data(), im.data());
            spectra[i * B] = .5 * re[0];
            spectra[i * B + N / 2] = .5 * im[0];
            for (unsigned k = 1; k < N / 2; ++k)
                spectra[i * B + k] = C(re[k], im[k]) * .5;
        }
    for (unsigned k = 0; k < B; ++k) {
        Matrix actual, target;
        for (unsigned c = 0; c < 4; ++c) {
            const C l = spectra[c * B + k], r = spectra[(4 + c) * B + k];
            const double w = c ? 1. / 3 : 1.;
            actual.a += w * std::norm(l);
            actual.d += w * std::norm(r);
            actual.b += w * l * std::conj(r);
        }
        actual.c = std::conj(actual.b);
        for (unsigned q = 0; q < design->directions; ++q) {
            const auto at = std::size_t(k) * design->directions + q, rt = std::size_t(B) * design->directions + at;
            const C l(design->hRe[at], design->hIm[at]), r(design->hRe[rt], design->hIm[rt]);
            const double w = set.quadrature.size() ? set.quadrature[q] : 1. / design->directions;
            target.a += w * std::norm(l);
            target.d += w * std::norm(r);
            target.b += w * l * std::conj(r);
        }
        target.c = std::conj(target.b);
        const double epsilon = std::max(1e-12, (actual.a + actual.d).real() * 1e-7);
        actual.a += epsilon;
        actual.d += epsilon;
        target.a += epsilon;
        target.d += epsilon;
        const Matrix correction = multiply(root(target), inverse(root(actual)));
        for (unsigned c = 0; c < 4; ++c) {
            const C l = spectra[c * B + k], r = spectra[(4 + c) * B + k];
            spectra[c * B + k] = correction.a * l + correction.b * r;
            spectra[(4 + c) * B + k] = correction.c * l + correction.d * r;
        }
    }
    for (unsigned c = 0; c < 4; ++c) {
        std::array<std::vector<float>, 2> impulse;
        for (unsigned e = 0; e < 2; ++e) {
            const unsigned i = e * 4 + c;
            impulse[e].resize(N);
            re[0] = float(spectra[i * B].real());
            im[0] = float(spectra[i * B + N / 2].real());
            for (unsigned k = 1; k < N / 2; ++k) {
                re[k] = float(spectra[i * B + k].real());
                im[k] = float(spectra[i * B + k].imag());
            }
            fft.inverse(re.data(), im.data(), impulse[e].data());
            for (auto &v : impulse[e])
                v /= N;
        }
        filters_[c].prepare(64, N, 2);
        const float *ir[] = {impulse[0].data(), impulse[1].data()};
        filters_[c].stage(ir, N);
    }
    return true;
}
void LateFieldDecoder::process(float *const *foa, float *left, float *right, unsigned frames) {
    for (unsigned at = 0; at < frames; at += chunk) {
        const unsigned n = std::min(chunk, frames - at);
        float *out[] = {scratch_[0].data(), scratch_[1].data()};
        for (unsigned c = 0; c < 4; ++c) {
            filters_[c].process(foa[c] + at, out, n);
            for (unsigned i = 0; i < n; ++i) {
                if (left)
                    left[at + i] += out[0][i];
                if (right)
                    right[at + i] += out[1][i];
            }
        }
    }
}
} // namespace mspatial::acoustics
