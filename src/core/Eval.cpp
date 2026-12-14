// SPDX-License-Identifier: Apache-2.0
// Objective evaluation: offline measurements of rendered audio. See marathon_spatial_eval.h for the methods and their sources.
#include "marathon_spatial/marathon_spatial_eval.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <limits>
#include <numeric>
#include <vector>

#include "core/Fft.hpp"
#include "hrtf/HrtfSet.hpp"

namespace {

using mspatial::core::RealFft;
using mspatial::hrtf::HrtfSet;
constexpr double kPi = 3.14159265358979323846;
constexpr std::uint32_t kWelch = 4096;

const HrtfSet* asSet(const ms_hrtf* h) { return reinterpret_cast<const HrtfSet*>(h); }

bool finitePositive(float x) { return std::isfinite(x) && x > 0.0f; }

// Welch spectra of one or two signals: auto spectra and the cross spectrum per bin (bin 0 is DC; the Nyquist bin is dropped).
struct Welch {
    std::uint32_t size{}, bins{};
    std::vector<double> xx, yy, xyRe, xyIm;
    void run(const float* x, const float* y, std::uint32_t frames, std::uint32_t fft) {
        size = fft;
        bins = fft / 2;
        xx.assign(bins, 0.0);
        yy.assign(bins, 0.0);
        xyRe.assign(bins, 0.0);
        xyIm.assign(bins, 0.0);
        RealFft f(fft);
        std::vector<float> window(fft), frame(fft), re(bins), im(bins), re2(bins), im2(bins);
        for (std::uint32_t n = 0; n < fft; ++n) window[n] = float(0.5 - 0.5 * std::cos(2.0 * kPi * n / fft));
        const auto spectrum = [&](const float* s, std::uint32_t at, float* r, float* i) {
            for (std::uint32_t n = 0; n < fft; ++n) frame[n] = s[at + n] * window[n];
            f.forward(frame.data(), r, i);
            i[0] = 0.0f;  // vDSP packs Nyquist there; bin 0 is DC only
        };
        for (std::uint32_t at = 0; at + fft <= frames; at += fft / 2) {
            spectrum(x, at, re.data(), im.data());
            if (y) spectrum(y, at, re2.data(), im2.data());
            for (std::uint32_t k = 0; k < bins; ++k) {
                xx[k] += double(re[k]) * re[k] + double(im[k]) * im[k];
                if (!y) continue;
                yy[k] += double(re2[k]) * re2[k] + double(im2[k]) * im2[k];
                // X conj(Y)
                xyRe[k] += double(re[k]) * re2[k] + double(im[k]) * im2[k];
                xyIm[k] += double(im[k]) * re2[k] - double(re[k]) * im2[k];
            }
        }
    }
    // Bins of [centre 2^-b/2, centre 2^b/2]; the nearest bin when the band is narrower than one.
    void band(float centre, float octaves, float rate, std::uint32_t& lo, std::uint32_t& hi) const {
        const double binHz = double(rate) / size;
        const double a = centre * std::pow(2.0, -0.5 * octaves) / binHz, b = centre * std::pow(2.0, 0.5 * octaves) / binHz;
        lo = std::uint32_t(std::clamp(std::ceil(a), 1.0, double(bins - 1)));
        hi = std::uint32_t(std::clamp(std::floor(b), 1.0, double(bins - 1)));
        if (hi < lo) lo = hi = std::uint32_t(std::clamp(std::round(centre / binHz), 1.0, double(bins - 1)));
    }
};

bool bandsValid(const float* centres, std::uint32_t bands, float rate) {
    if (!centres || !bands) return false;
    for (std::uint32_t b = 0; b < bands; ++b)
        if (!finitePositive(centres[b]) || centres[b] >= 0.5f * rate) return false;
    return true;
}

// RBJ band-pass (0 dB peak), Q for the given bandwidth in octaves.
struct Biquad {
    double b0{}, b1{}, b2{}, a1{}, a2{}, z1{}, z2{};
    static Biquad bandPass(double hz, double rate, double octaves) {
        const double w = 2.0 * kPi * hz / rate, s = std::sin(w);
        const double alpha = s * std::sinh(std::log(2.0) / 2.0 * octaves * w / s);
        const double a0 = 1.0 + alpha;
        Biquad q;
        q.b0 = alpha / a0;
        q.b1 = 0.0;
        q.b2 = -alpha / a0;
        q.a1 = -2.0 * std::cos(w) / a0;
        q.a2 = (1.0 - alpha) / a0;
        return q;
    }
    double run(double x) {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

// ERB of the auditory filter at f (Glasberg and Moore 1990), and centres one ERB apart from low to high.
double erb(double hz) { return 24.7 * (4.37 * hz / 1000.0 + 1.0); }
std::vector<double> erbCentres(double low, double high) {
    const auto number = [](double f) { return 21.4 * std::log10(4.37 * f / 1000.0 + 1.0); };
    const auto inverse = [](double e) { return (std::pow(10.0, e / 21.4) - 1.0) * 1000.0 / 4.37; };
    std::vector<double> out;
    for (double e = number(low); e <= number(high) + 1e-9; e += 1.0) out.push_back(inverse(e));
    return out;
}
// Levels (dB) of a power spectrum (bins of binHz) through fourth-order gammatone magnitude weights |G|^2 = (1 + ((f - fc) / b)^2)^-4,
// b = 1.019 ERB(fc) (Patterson et al. 1987; Glasberg and Moore 1990).
std::vector<double> gammatoneLevels(const std::vector<double>& power, double binHz, const std::vector<double>& centres) {
    std::vector<double> out(centres.size());
    for (std::size_t c = 0; c < centres.size(); ++c) {
        const double b = 1.019 * erb(centres[c]);
        double sum = 0.0, weight = 0.0;
        const std::size_t lo = std::size_t(std::max(1.0, std::floor((centres[c] - 4.0 * b) / binHz)));
        const std::size_t hi = std::min(power.size() - 1, std::size_t(std::ceil((centres[c] + 4.0 * b) / binHz)));
        for (std::size_t k = lo; k <= hi; ++k) {
            const double d = (k * binHz - centres[c]) / b, w = 1.0 / std::pow(1.0 + d * d, 4.0);
            sum += w * power[k];
            weight += w;
        }
        out[c] = 10.0 * std::log10(std::max(weight > 0.0 ? sum / weight : 0.0, 1e-30));
    }
    return out;
}
std::vector<double> powerSpectrum(const float* x, std::uint32_t frames, std::uint32_t fft) {
    RealFft f(fft);
    std::vector<float> frame(fft, 0.0f), re(fft / 2), im(fft / 2);
    std::copy_n(x, std::min(frames, fft), frame.begin());
    f.forward(frame.data(), re.data(), im.data());
    std::vector<double> p(fft / 2);
    p[0] = double(re[0]) * re[0];
    for (std::uint32_t k = 1; k < fft / 2; ++k) p[k] = double(re[k]) * re[k] + double(im[k]) * im[k];
    return p;
}
std::uint32_t pow2AtLeast(std::uint32_t n) {
    std::uint32_t s = 1;
    while (s < n) s <<= 1;
    return s;
}

double iaccOf(const float* l, const float* r, std::uint32_t frames, std::uint32_t maxLag, int* bestLag) {
    double el = 0.0, er = 0.0;
    for (std::uint32_t n = 0; n < frames; ++n) {
        el += double(l[n]) * l[n];
        er += double(r[n]) * r[n];
    }
    if (el <= 0.0 || er <= 0.0) return 0.0;
    double best = 0.0;
    int at = 0;
    for (int lag = -int(maxLag); lag <= int(maxLag); ++lag) {
        double sum = 0.0;
        for (std::uint32_t n = 0; n < frames; ++n) {
            const long m = long(n) + lag;
            if (m >= 0 && m < long(frames)) sum += double(l[n]) * r[m];
        }
        if (std::abs(sum) > best) {
            best = std::abs(sum);
            at = lag;
        }
    }
    if (bestLag) *bestLag = at;
    return best / std::sqrt(el * er);
}

}  // namespace

extern "C" {

uint32_t ms_eval_third_octaves(float low, float high, float* centres, uint32_t capacity) {
    uint32_t count = 0;
    for (int k = -30; k <= 20; ++k) {
        const float f = float(1000.0 * std::pow(10.0, k / 10.0));
        if (f < low * 0.999f || f > high * 1.001f) continue;
        if (centres && count < capacity) centres[count] = f;
        ++count;
    }
    return count;
}

ms_status ms_eval_coherence(const float* left, const float* right, uint32_t frames, float rate, const float* centres, uint32_t bands,
                            float octaves, float* coherence) {
    if (!left || !right || !coherence || frames < kWelch || !finitePositive(rate) || !finitePositive(octaves) ||
        !bandsValid(centres, bands, rate))
        return MS_ERR_INVALID_ARGUMENT;
    // Frame by frame, so each frame can count equally in each band: a decaying tail's late frames are as much evidence as its first.
    std::vector<double> xy(bands, 0.0), xx(bands, 0.0), yy(bands, 0.0);
    Welch probe;
    probe.size = kWelch;
    probe.bins = kWelch / 2;
    std::vector<std::uint32_t> lo(bands), hi(bands);
    for (uint32_t b = 0; b < bands; ++b) probe.band(centres[b], octaves, rate, lo[b], hi[b]);
    for (std::uint32_t at = 0; at + kWelch <= frames; at += kWelch / 2) {
        Welch w;
        w.run(left + at, right + at, kWelch, kWelch);
        for (uint32_t b = 0; b < bands; ++b) {
            double fxy = 0.0, fxx = 0.0, fyy = 0.0;
            for (std::uint32_t k = lo[b]; k <= hi[b]; ++k) {
                fxy += w.xyRe[k];
                fxx += w.xx[k];
                fyy += w.yy[k];
            }
            const double power = 0.5 * (fxx + fyy);
            if (!(power > 1e-30)) continue;
            xy[b] += fxy / power;
            xx[b] += fxx / power;
            yy[b] += fyy / power;
        }
    }
    for (uint32_t b = 0; b < bands; ++b) coherence[b] = xx[b] > 0.0 && yy[b] > 0.0 ? float(xy[b] / std::sqrt(xx[b] * yy[b])) : 0.0f;
    return MS_OK;
}

ms_status ms_eval_band_levels(const float* signal, uint32_t frames, float rate, const float* centres, uint32_t bands, float octaves,
                              float* level) {
    if (!signal || !level || frames < kWelch || !finitePositive(rate) || !finitePositive(octaves) || !bandsValid(centres, bands, rate))
        return MS_ERR_INVALID_ARGUMENT;
    Welch w;
    w.run(signal, nullptr, frames, kWelch);
    for (uint32_t b = 0; b < bands; ++b) {
        std::uint32_t lo, hi;
        w.band(centres[b], octaves, rate, lo, hi);
        double p = 0.0;
        for (std::uint32_t k = lo; k <= hi; ++k) p += w.xx[k];
        level[b] = float(10.0 * std::log10(std::max(p, 1e-30)));
    }
    return MS_OK;
}

ms_status ms_eval_iacc(const float* left, const float* right, uint32_t frames, float rate, float maxLagSeconds, float* iacc, float* lagSeconds) {
    if (!left || !right || !iacc || !frames || !finitePositive(rate) || !(maxLagSeconds >= 0.0f && maxLagSeconds <= 0.01f))
        return MS_ERR_INVALID_ARGUMENT;
    const std::uint32_t maxLag = std::uint32_t(std::lround((maxLagSeconds > 0.0f ? maxLagSeconds : 0.001f) * rate));
    int lag = 0;
    *iacc = float(iaccOf(left, right, frames, maxLag, &lag));
    if (lagSeconds) *lagSeconds = float(lag) / rate;
    return MS_OK;
}

ms_status ms_eval_decay_ir(const float* response, uint32_t frames, float rate, float bandHz, ms_eval_decay* out) {
    if (!response || !out || frames < 64 || !finitePositive(rate) || !(bandHz >= 0.0f && bandHz < 0.35f * rate)) return MS_ERR_INVALID_ARGUMENT;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    *out = {nan, nan, nan, nan, nan, nan, 0.0f};
    std::vector<double> x(response, response + frames);
    if (bandHz > 0.0f) {
        // Time reversed: reverse, filter (two octave band-passes in cascade), reverse again.
        std::reverse(x.begin(), x.end());
        Biquad a = Biquad::bandPass(bandHz, rate, 1.0), b = Biquad::bandPass(bandHz, rate, 1.0);
        for (double& v : x) v = b.run(a.run(v));
        std::reverse(x.begin(), x.end());
    }
    double peak = 0.0;
    for (double v : x) peak = std::max(peak, std::abs(v));
    if (peak <= 0.0) return MS_ERR_NOT_FOUND;
    std::size_t start = 0;
    while (start < x.size() && std::abs(x[start]) < peak * 0.1) ++start;  // 20 dB below the peak
    const std::size_t n = x.size() - start;
    std::vector<double> schroeder(n);
    double tail = 0.0;
    for (std::size_t i = n; i-- > 0;) {
        tail += x[start + i] * x[start + i];
        schroeder[i] = tail;
    }
    const double total = schroeder[0];
    if (total <= 0.0) return MS_ERR_NOT_FOUND;
    std::vector<double> db(n);
    for (std::size_t i = 0; i < n; ++i) db[i] = 10.0 * std::log10(std::max(schroeder[i] / total, 1e-30));
    // The curve falls to -infinity at the end of a finite response; trust it only down to where the remaining energy is still above
    // 1e-12 of the total.
    std::size_t usable = n;
    while (usable > 1 && db[usable - 1] < -120.0) --usable;
    out->range_db = float(-db[usable - 1]);
    const auto fit = [&](double top, double bottom) -> float {
        if (-db[usable - 1] < -bottom + 10.0) return nan;  // 10 dB of margin below the range
        double sx = 0, sy = 0, sxx = 0, sxy = 0;
        std::size_t count = 0;
        for (std::size_t i = 0; i < usable; ++i) {
            if (db[i] > top || db[i] < bottom) continue;
            const double t = double(i) / rate;
            sx += t;
            sy += db[i];
            sxx += t * t;
            sxy += t * db[i];
            ++count;
        }
        if (count < 4) return nan;
        const double slope = (count * sxy - sx * sy) / (count * sxx - sx * sx);
        return slope < 0.0 ? float(-60.0 / slope) : nan;
    };
    out->edt_seconds = fit(0.0, -10.0);
    out->t20_seconds = fit(-5.0, -25.0);
    out->t30_seconds = fit(-5.0, -35.0);
    const auto earlyEnergy = [&](double seconds) {
        const std::size_t at = std::min(n, std::size_t(std::lround(seconds * rate)));
        return total - (at < n ? schroeder[at] : 0.0);
    };
    const double e50 = earlyEnergy(0.050), e80 = earlyEnergy(0.080);
    if (total - e50 > 0.0) out->c50_db = float(10.0 * std::log10(e50 / (total - e50)));
    if (total - e80 > 0.0) out->c80_db = float(10.0 * std::log10(e80 / (total - e80)));
    out->d50 = float(e50 / total);
    return MS_OK;
}

ms_status ms_eval_colouration(const float* response, uint32_t frames, float rate, float low, float high, ms_eval_colouration_result* out) {
    if (!response || !out || frames < 16 || !finitePositive(rate) || !finitePositive(low) || !(high > low) || high >= 0.5f * rate)
        return MS_ERR_INVALID_ARGUMENT;
    const std::uint32_t fft = std::max<std::uint32_t>(pow2AtLeast(frames), 4096);
    const auto p = powerSpectrum(response, frames, fft);
    const double binHz = double(rate) / fft;
    float centres[64];
    const std::uint32_t bands = std::min<std::uint32_t>(ms_eval_third_octaves(low, high, centres, 64), 64);
    std::vector<double> levels;
    for (std::uint32_t b = 0; b < bands; ++b) {
        const double lo = centres[b] * std::pow(2.0, -1.0 / 6.0), hi = centres[b] * std::pow(2.0, 1.0 / 6.0);
        double sum = 0.0;
        std::size_t count = 0;
        for (std::size_t k = std::size_t(std::ceil(lo / binHz)); k <= std::size_t(hi / binHz) && k < p.size(); ++k) {
            sum += p[k];
            ++count;
        }
        if (!count) {
            const std::size_t k = std::min(p.size() - 1, std::size_t(std::lround(centres[b] / binHz)));
            sum = p[k];
            count = 1;
        }
        levels.push_back(10.0 * std::log10(std::max(sum / count, 1e-30)));
    }
    if (levels.empty()) return MS_ERR_INVALID_ARGUMENT;
    const double mean = std::accumulate(levels.begin(), levels.end(), 0.0) / levels.size();
    double var = 0.0;
    for (double l : levels) var += (l - mean) * (l - mean);
    const auto [mn, mx] = std::minmax_element(levels.begin(), levels.end());
    double logSum = 0.0, sum = 0.0;
    std::size_t count = 0;
    for (std::size_t k = std::size_t(std::ceil(low / binHz)); k <= std::size_t(high / binHz) && k < p.size(); ++k) {
        const double v = std::max(p[k], 1e-30);
        logSum += std::log(v);
        sum += v;
        ++count;
    }
    out->deviation_db = float(std::sqrt(var / levels.size()));
    out->peak_to_peak_db = float(*mx - *mn);
    out->flatness = count ? float(std::exp(logSum / count) / (sum / count)) : 0.0f;
    return MS_OK;
}

ms_status ms_eval_separation(const float* ipsi, const float* contra, uint32_t frames, float rate, const float* centres, uint32_t bands,
                             float* separation) {
    if (!ipsi || !contra || !separation || frames < kWelch || !finitePositive(rate) || !bandsValid(centres, bands, rate))
        return MS_ERR_INVALID_ARGUMENT;
    Welch w;
    w.run(ipsi, contra, frames, kWelch);
    for (uint32_t b = 0; b < bands; ++b) {
        std::uint32_t lo, hi;
        w.band(centres[b], 1.0f / 3.0f, rate, lo, hi);
        double pi = 0.0, pc = 0.0;
        for (std::uint32_t k = lo; k <= hi; ++k) {
            pi += w.xx[k];
            pc += w.yy[k];
        }
        separation[b] = float(10.0 * std::log10(std::max(pi, 1e-30) / std::max(pc, 1e-30)));
    }
    return MS_OK;
}

ms_status ms_eval_localisation(const ms_hrtf* renderedHandle, const ms_hrtf* listenerHandle, float lateral, float sensitivity,
                               ms_eval_localisation_result* out) {
    if (!renderedHandle || !listenerHandle || !out || !std::isfinite(lateral) || std::abs(lateral) > 60.0f || !(sensitivity >= 0.0f))
        return MS_ERR_INVALID_ARGUMENT;
    *out = {};
    const HrtfSet& rendered = *asSet(renderedHandle);
    const HrtfSet& listener = *asSet(listenerHandle);
    if (std::abs(rendered.sampleRate - listener.sampleRate) > 0.5f) return MS_ERR_RATE_MISMATCH;
    const double rate = rendered.sampleRate;
    const double top = std::min(18000.0, 0.45 * rate);
    const auto centres = erbCentres(700.0, top);
    if (centres.size() < 4) return MS_ERR_UNSUPPORTED;
    const double S = sensitivity > 0.0f ? sensitivity : 0.5, gamma = 6.0, phi = 13.0, epsilon = 17.0;  // Baumgartner et al. 2014
    // Per set: the sagittal plane's directions (lateral within 5 degrees), their polar angles, and per ear the positive spectral
    // gradients of the DTF in ERB bands.
    struct Plane {
        std::vector<double> polar;
        std::vector<std::vector<double>> gradient[2];
    };
    const auto analyse = [&](const HrtfSet& s) {
        const std::uint32_t fft = std::max<std::uint32_t>(512, pow2AtLeast(s.taps * 2));
        const double binHz = rate / fft;
        std::vector<std::vector<double>> power(std::size_t(s.directions) * 2);
        std::vector<double> ctf[2] = {std::vector<double>(fft / 2, 0.0), std::vector<double>(fft / 2, 0.0)};
        for (std::uint32_t d = 0; d < s.directions; ++d)
            for (int ear = 0; ear < 2; ++ear) {
                auto& p = power[std::size_t(d) * 2 + ear];
                p = powerSpectrum(s.filters.data() + (std::size_t(d) * 2 + ear) * s.taps, s.taps, fft);
                const double q = s.quadrature.size() ? s.quadrature[d] : 1.0 / s.directions;
                for (std::size_t k = 0; k < p.size(); ++k) ctf[ear][k] += q * p[k];  // RMS over directions: the common part
            }
        Plane plane;
        for (std::uint32_t d = 0; d < s.directions; ++d) {
            const double x = s.dirs[d * 3], y = s.dirs[d * 3 + 1], z = s.dirs[d * 3 + 2];  // +x right, +y up, +z behind
            const double lat = std::asin(std::clamp(x, -1.0, 1.0)) * 180.0 / kPi;
            if (std::abs(lat - lateral) > 5.0) continue;
            double polar = std::atan2(y, -z) * 180.0 / kPi;  // 0 front, 90 above, 180 behind
            if (polar < -90.0) polar += 360.0;
            plane.polar.push_back(polar);
            for (int ear = 0; ear < 2; ++ear) {
                std::vector<double> dtf = power[std::size_t(d) * 2 + ear];
                for (std::size_t k = 0; k < dtf.size(); ++k) dtf[k] /= std::max(ctf[ear][k], 1e-30);
                const auto levels = gammatoneLevels(dtf, binHz, centres);
                std::vector<double> g(levels.size() - 1);
                for (std::size_t b = 0; b + 1 < levels.size(); ++b) g[b] = std::max(levels[b + 1] - levels[b], 0.0);
                plane.gradient[ear].push_back(std::move(g));
            }
        }
        return plane;
    };
    const Plane target = analyse(rendered), templ = analyse(listener);
    if (target.polar.empty() || templ.polar.size() < 3) return MS_OK;
    // Template order by polar angle, for interpolation onto a 1 degree grid from -90 to 270.
    std::vector<std::size_t> order(templ.polar.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return templ.polar[a] < templ.polar[b]; });
    const double wRight = 1.0 / (1.0 + std::exp(-lateral / phi)), wEar[2] = {1.0 - wRight, wRight};
    constexpr int kGrid = 360;
    std::vector<double> kernel(kGrid);
    for (int i = 0; i < kGrid; ++i) {
        const double d = std::min(i, kGrid - i);
        kernel[i] = std::exp(-0.5 * d * d / (epsilon * epsilon));
    }
    double localSquares = 0.0, quadrant = 0.0;
    std::uint32_t targets = 0;
    for (std::size_t t = 0; t < target.polar.size(); ++t) {
        const double polarT = target.polar[t];
        if (polarT < -30.0 || polarT > 210.0) continue;
        std::vector<double> sim(templ.polar.size());
        for (std::size_t j = 0; j < templ.polar.size(); ++j) {
            double s = 0.0;
            for (int ear = 0; ear < 2; ++ear) {
                const auto& a = target.gradient[ear][t];
                const auto& b = templ.gradient[ear][j];
                double delta = 0.0;
                for (std::size_t k = 0; k < a.size(); ++k) delta += std::abs(a[k] - b[k]);
                delta /= double(a.size());
                s += wEar[ear] * (1.0 - 1.0 / (1.0 + std::exp(-gamma * (delta - S))));
            }
            sim[j] = s;
        }
        // Onto the grid, linearly between neighbouring template angles, wrapping round.
        std::vector<double> grid(kGrid), pmv(kGrid, 0.0);
        for (int i = 0; i < kGrid; ++i) {
            const double angle = -90.0 + i;
            std::size_t hi = 0;
            while (hi < order.size() && templ.polar[order[hi]] < angle) ++hi;
            const std::size_t a = order[(hi + order.size() - 1) % order.size()], b = order[hi % order.size()];
            double pa = templ.polar[a], pb = templ.polar[b];
            if (pb < pa) pb += 360.0;
            double x = angle;
            if (x < pa) x += 360.0;
            const double span = pb - pa;
            const double u = span > 1e-9 ? std::clamp((x - pa) / span, 0.0, 1.0) : 0.0;
            grid[i] = sim[a] + u * (sim[b] - sim[a]);
        }
        for (int i = 0; i < kGrid; ++i)
            for (int k = 0; k < kGrid; ++k) pmv[(i + k) % kGrid] += grid[i] * kernel[k];
        const double norm = std::accumulate(pmv.begin(), pmv.end(), 0.0);
        if (norm <= 0.0) continue;
        double localSum = 0.0, localWeight = 0.0, confused = 0.0;
        for (int i = 0; i < kGrid; ++i) {
            const double p = pmv[i] / norm;
            double e = std::fmod(-90.0 + i - polarT + 540.0, 360.0) - 180.0;
            if (std::abs(e) < 90.0) {
                localSum += p * e * e;
                localWeight += p;
            } else
                confused += p;
        }
        localSquares += localWeight > 0.0 ? localSum / localWeight : 0.0;
        quadrant += confused;
        ++targets;
    }
    if (!targets) return MS_OK;
    out->targets = targets;
    out->polar_error_degrees = float(std::sqrt(localSquares / targets));
    out->quadrant_error_rate = float(quadrant / targets);
    return MS_OK;
}

ms_status ms_eval_externalisation(const float* left, const float* right, const float* refLeft, const float* refRight, uint32_t frames,
                                  float rate, ms_eval_externalisation_result* out) {
    if (!left || !right || !refLeft || !refRight || !out || frames < 16 || !finitePositive(rate) || rate < 16000.0f)
        return MS_ERR_INVALID_ARGUMENT;
    const std::uint32_t fft = std::max<std::uint32_t>(512, pow2AtLeast(frames));
    const double binHz = double(rate) / fft;
    const auto centres = erbCentres(700.0, std::min(18000.0, 0.45 * rate));
    const auto levels = [&](const float* x) { return gammatoneLevels(powerSpectrum(x, frames, fft), binHz, centres); };
    const auto l = levels(left), r = levels(right), rl = levels(refLeft), rr = levels(refRight);
    double msg = 0.0;
    for (std::size_t b = 0; b + 1 < centres.size(); ++b)
        msg += std::abs((l[b + 1] - l[b]) - (rl[b + 1] - rl[b])) + std::abs((r[b + 1] - r[b]) - (rr[b + 1] - rr[b]));
    msg /= 2.0 * double(centres.size() - 1);
    std::vector<double> diff(centres.size());
    for (std::size_t b = 0; b < centres.size(); ++b) diff[b] = (l[b] - r[b]) - (rl[b] - rr[b]);
    const double mean = std::accumulate(diff.begin(), diff.end(), 0.0) / diff.size();
    double var = 0.0;
    for (double d : diff) var += (d - mean) * (d - mean);
    const std::uint32_t lag = std::uint32_t(std::lround(0.001 * rate));
    const double ic = std::abs(iaccOf(left, right, frames, lag, nullptr) - iaccOf(refLeft, refRight, frames, lag, nullptr));
    out->msg_db = float(msg);
    out->iss_db = float(std::sqrt(var / diff.size()));
    out->ic_deviation = float(ic);
    out->index = float(0.5 * std::exp(-msg / 2.0) + 0.3 * std::exp(-out->iss_db / 3.0) + 0.2 * std::exp(-ic / 0.2));
    return MS_OK;
}

}  // extern "C"
