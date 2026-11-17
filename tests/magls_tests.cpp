// SPDX-License-Identifier: Apache-2.0
// Binaural decoding of the ambisonic mix: least squares against magnitude least squares (Schoerkhuber, Zaunschirm and
// Hoeldrich 2018) and magnitude least squares with the diffuse-field covariance constraint (Zaunschirm, Schoerkhuber and
// Hoeldrich 2018), at orders 1 to 3 on the rigid-sphere HRTF, so it needs no data files and opens no device. Errors are
// measured at the set's own 1024 directions (quadrature weighted) from the designed impulse responses, end fade included:
// with at most 16 unknowns per bin fitted to 1024 directions this is close to a held-out measure, but it is not one.
// None of this says how it sounds.
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <memory>
#include <vector>

#include "core/Ambisonics.hpp"
#include "core/Fft.hpp"
#include "hrtf/HrtfSet.hpp"
#include "marathon_spatial/marathon_spatial.h"

using namespace mspatial;
using core::DecoderMethod;
using cd = std::complex<double>;

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr float kRate = 48000.0f;
constexpr float kRadius = 0.0875f;
constexpr double kTopHz = 16000.0;

const char* name(DecoderMethod m) {
    switch (m) {
        case DecoderMethod::LeastSquares: return "LS";
        case DecoderMethod::MagLs: return "MagLS";
        case DecoderMethod::MagLsCovariance: return "MagLS+cov";
    }
    return "?";
}

// The decode's spectrum at every direction and the reference: [ear][bin][direction].
struct Evaluated {
    std::uint32_t Q{}, bins{}, N{};
    double lowHz{}, highHz{};
    std::vector<cd> s, h;
    cd synth(int ear, std::uint32_t k, std::uint32_t q) const { return s[(static_cast<std::size_t>(ear) * bins + k) * Q + q]; }
    cd ref(int ear, std::uint32_t k, std::uint32_t q) const { return h[(static_cast<std::size_t>(ear) * bins + k) * Q + q]; }
    double hz(std::uint32_t k) const { return k * static_cast<double>(kRate) / N; }
};

Evaluated evaluate(const core::DecoderDesign& d) {
    Evaluated e;
    e.Q = d.directions;
    e.bins = d.bins;
    e.N = d.fftSize;
    e.lowHz = d.transitionLowHz;
    e.highHz = d.transitionHighHz;
    const std::uint32_t C = d.channels, N = d.fftSize, B = d.bins, Q = d.directions;
    std::vector<cd> channel(static_cast<std::size_t>(2) * C * B);  // [ear][channel][bin]
    core::RealFft fft(N);
    std::vector<float> time(N), re(N / 2), im(N / 2);
    for (std::uint32_t ear = 0; ear < 2; ++ear)
        for (std::uint32_t c = 0; c < C; ++c) {
            const float* f = d.filters.data() + (static_cast<std::size_t>(ear) * C + c) * N;
            std::copy(f, f + N, time.begin());
            fft.forward(time.data(), re.data(), im.data());
            cd* out = channel.data() + (static_cast<std::size_t>(ear) * C + c) * B;
            out[0] = cd(re[0] * 0.5, 0.0);
            out[N / 2] = cd(im[0] * 0.5, 0.0);
            for (std::uint32_t k = 1; k < N / 2; ++k) out[k] = cd(re[k] * 0.5, im[k] * 0.5);
        }
    e.s.assign(static_cast<std::size_t>(2) * B * Q, cd());
    e.h.resize(e.s.size());
    for (std::uint32_t ear = 0; ear < 2; ++ear)
        for (std::uint32_t k = 0; k < B; ++k)
            for (std::uint32_t q = 0; q < Q; ++q) {
                cd sum;
                for (std::uint32_t c = 0; c < C; ++c) sum += static_cast<double>(d.Y[static_cast<std::size_t>(q) * C + c]) * channel[(static_cast<std::size_t>(ear) * C + c) * B + k];
                const std::size_t at = (static_cast<std::size_t>(ear) * B + k) * Q + q;
                e.s[at] = sum;
                e.h[at] = cd(d.hRe[at], d.hIm[at]);
            }
    return e;
}

struct Metrics {
    double magnitudeErrorDb{};   // Mean |20 log10(|s| / |h|)| above the transition, both ears, quadrature weighted.
    double coherenceError{};     // Mean |IC_decode - IC_set| of a diffuse field above the transition.
    double coherenceSet{}, coherenceDecode{};
    double worstBandEnergyDb{};  // Largest |diffuse energy error| over ears and octave bands above the transition.
    double broadbandEnergyDb{};  // Largest |diffuse energy error| of either ear, 100 Hz to 16 kHz.
};

Metrics measure(const Evaluated& e, const std::vector<float>& w, double fromHz) {
    Metrics m;
    double errorSum = 0.0, weightSum = 0.0;
    std::uint32_t coherenceBins = 0;
    double band[2][8]{}, bandRef[2][8]{}, broad[2]{}, broadRef[2]{};
    for (std::uint32_t k = 1; k < e.bins; ++k) {
        const double f = e.hz(k);
        if (f < 100.0 || f > kTopHz) continue;
        cd cs[2][2]{}, ch[2][2]{};
        for (std::uint32_t q = 0; q < e.Q; ++q) {
            const cd s[2] = {e.synth(0, k, q), e.synth(1, k, q)};
            const cd h[2] = {e.ref(0, k, q), e.ref(1, k, q)};
            for (int i = 0; i < 2; ++i)
                for (int j = 0; j < 2; ++j) {
                    cs[i][j] += static_cast<double>(w[q]) * std::conj(s[i]) * s[j];
                    ch[i][j] += static_cast<double>(w[q]) * std::conj(h[i]) * h[j];
                }
            if (f >= fromHz)
                for (int ear = 0; ear < 2; ++ear) {
                    errorSum += w[q] * std::abs(20.0 * std::log10((std::abs(s[ear]) + 1e-9) / (std::abs(h[ear]) + 1e-9)));
                    weightSum += w[q];
                }
        }
        for (int ear = 0; ear < 2; ++ear) {
            broad[ear] += cs[ear][ear].real();
            broadRef[ear] += ch[ear][ear].real();
        }
        if (f < fromHz) continue;
        const double icS = std::abs(cs[0][1]) / std::sqrt(cs[0][0].real() * cs[1][1].real());
        const double icH = std::abs(ch[0][1]) / std::sqrt(ch[0][0].real() * ch[1][1].real());
        m.coherenceError += std::abs(icS - icH);
        m.coherenceSet += icH;
        m.coherenceDecode += icS;
        ++coherenceBins;
        const int octave = std::min(7, static_cast<int>(std::floor(std::log2(f / fromHz))));
        for (int ear = 0; ear < 2; ++ear) {
            band[ear][octave] += cs[ear][ear].real();
            bandRef[ear][octave] += ch[ear][ear].real();
        }
    }
    m.magnitudeErrorDb = errorSum / weightSum;
    m.coherenceError /= coherenceBins;
    m.coherenceSet /= coherenceBins;
    m.coherenceDecode /= coherenceBins;
    for (int ear = 0; ear < 2; ++ear) {
        for (int b = 0; b < 8; ++b)
            if (bandRef[ear][b] > 0.0) m.worstBandEnergyDb = std::max(m.worstBandEnergyDb, std::abs(10.0 * std::log10(band[ear][b] / bandRef[ear][b])));
        m.broadbandEnergyDb = std::max(m.broadbandEnergyDb, std::abs(10.0 * std::log10(broad[ear] / broadRef[ear])));
    }
    return m;
}

// Interaural time (seconds) and level (dB) differences below a frequency, from the low-passed cross-spectrum.
void lowBand(const Evaluated& e, std::uint32_t q, double topHz, bool reference, double& itd, double& ild) {
    const std::uint32_t N = e.N * 4;  // Zero-padded for a finer lag.
    core::RealFft fft(N);
    std::vector<float> re(N / 2, 0.0f), im(N / 2, 0.0f), time(N);
    double energy[2]{};
    for (std::uint32_t k = 1; k < e.bins && e.hz(k) < topHz; ++k) {
        const cd l = reference ? e.ref(0, k, q) : e.synth(0, k, q);
        const cd r = reference ? e.ref(1, k, q) : e.synth(1, k, q);
        const double t = e.hz(k) / topHz;
        const double taper = t > 0.8 ? 0.5 + 0.5 * std::cos(M_PI * (t - 0.8) / 0.2) : 1.0;
        const cd x = l * std::conj(r) * taper;
        re[k] = static_cast<float>(x.real());
        im[k] = static_cast<float>(x.imag());
        if (e.hz(k) >= 200.0) {
            energy[0] += std::norm(l);
            energy[1] += std::norm(r);
        }
    }
    fft.inverse(re.data(), im.data(), time.data());
    // Lag of the left ear relative to the right within +-1 ms, interpolated.
    const int span = static_cast<int>(0.001 * kRate * 4);
    int best = 0;
    float peak = -1e30f;
    for (int lag = -span; lag <= span; ++lag) {
        const float v = time[(lag + static_cast<int>(N)) % N];
        if (v > peak) {
            peak = v;
            best = lag;
        }
    }
    const float a = time[(best - 1 + static_cast<int>(N)) % N], b = peak, c = time[(best + 1) % N];
    const double offset = (a - 2 * b + c) != 0.0f ? 0.5 * (a - c) / (a - 2 * b + c) : 0.0;
    itd = (best + offset) / (kRate * 4.0);
    ild = 10.0 * std::log10(energy[0] / energy[1]);
}

}  // namespace

int main() {
    const std::unique_ptr<hrtf::HrtfSet> set = hrtf::buildSphereSet(kRadius, kRate);
    check(set != nullptr, "rigid-sphere set built");
    if (!set) return 1;
    std::vector<float> w(set->quadrature.data(), set->quadrature.data() + set->directions);
    // Near-horizontal directions on the left half, for the interaural differences.
    std::vector<std::uint32_t> lateral;
    for (std::uint32_t q = 0; q < set->directions; ++q) {
        const float x = set->dirs[q * 3ull], y = set->dirs[q * 3ull + 1];
        if (std::abs(y) < 0.17f && x < -0.2f) lateral.push_back(q);
    }
    check(lateral.size() >= 20, "enough lateral directions for ITD and ILD");

    const DecoderMethod methods[3] = {DecoderMethod::LeastSquares, DecoderMethod::MagLs, DecoderMethod::MagLsCovariance};
    for (std::uint32_t order = 1; order <= 3; ++order) {
        std::printf("order %u: MagLS cut-on %.0f Hz\n", order, core::magLsCutoffHz(order, kRadius));
        Evaluated ev[3];
        Metrics m[3];
        double fromHz = 0.0, lowHz = 0.0;
        for (int i = 0; i < 3; ++i) {
            const auto start = std::chrono::steady_clock::now();
            const std::unique_ptr<core::DecoderDesign> d = core::designDecoder(*set, order, methods[i]);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            check(d != nullptr, "decoder designed");
            if (!d) return 1;
            ev[i] = evaluate(*d);
            if (i == 1) {
                fromHz = d->transitionHighHz;
                lowHz = d->transitionLowHz;
            }
            std::printf("    %-9s designed in %.0f ms\n", name(methods[i]), ms);
        }
        for (int i = 0; i < 3; ++i) {
            m[i] = measure(ev[i], w, fromHz);
            std::printf("    %-9s above %.0f Hz: magnitude error %.2f dB, diffuse IC %.3f (set %.3f, mean |error| %.3f), "
                        "diffuse energy worst octave %.2f dB, broadband %.2f dB\n",
                        name(methods[i]), fromHz, m[i].magnitudeErrorDb, m[i].coherenceDecode, m[i].coherenceSet, m[i].coherenceError,
                        m[i].worstBandEnergyDb, m[i].broadbandEnergyDb);
        }
        char text[200];
        std::snprintf(text, sizeof text, "order %u: MagLS magnitude error above the cut-on below 60%% of LS (%.2f vs %.2f dB)", order,
                      m[1].magnitudeErrorDb, m[0].magnitudeErrorDb);
        check(m[1].magnitudeErrorDb < 0.6 * m[0].magnitudeErrorDb, text);
        std::snprintf(text, sizeof text, "order %u: MagLS+cov magnitude error below 60%% of LS (%.2f vs %.2f dB)", order,
                      m[2].magnitudeErrorDb, m[0].magnitudeErrorDb);
        check(m[2].magnitudeErrorDb < 0.6 * m[0].magnitudeErrorDb, text);
        std::snprintf(text, sizeof text, "order %u: MagLS+cov diffuse coherence within 0.03 of the set's (%.3f)", order, m[2].coherenceError);
        check(m[2].coherenceError < 0.03, text);
        std::snprintf(text, sizeof text, "order %u: MagLS+cov coherence closer to the set's than LS (%.3f vs %.3f)", order,
                      m[2].coherenceError, m[0].coherenceError);
        check(m[2].coherenceError < m[0].coherenceError, text);
        std::snprintf(text, sizeof text, "order %u: MagLS+cov diffuse energy within 0.5 dB in every octave above the cut-on (%.2f dB)", order,
                      m[2].worstBandEnergyDb);
        check(m[2].worstBandEnergyDb < 0.5, text);
        std::snprintf(text, sizeof text, "order %u: MagLS and MagLS+cov broadband diffuse energy within 0.5 dB (%.2f, %.2f dB)", order,
                      m[1].broadbandEnergyDb, m[2].broadbandEnergyDb);
        check(m[1].broadbandEnergyDb < 0.5 && m[2].broadbandEnergyDb < 0.5, text);

        // Below the cut-on the magnitude methods keep the least-squares interaural differences. The designed spectra are equal
        // there; what differs is leakage from the band above through the filters' end fade, so the bounds are half a sample of
        // ITD and 0.3 dB of ILD, below the usual just-noticeable differences (about 10 to 20 us and 0.5 to 1 dB).
        double worstItd[3]{}, worstIld[3]{}, lsItdError = 0.0;
        for (std::uint32_t q : lateral) {
            double itd[3], ild[3], refItd, refIld;
            for (int i = 0; i < 3; ++i) lowBand(ev[i], q, lowHz, false, itd[i], ild[i]);
            lowBand(ev[0], q, lowHz, true, refItd, refIld);
            lsItdError = std::max(lsItdError, std::abs(itd[0] - refItd));
            for (int i = 1; i < 3; ++i) {
                worstItd[i] = std::max(worstItd[i], std::abs(itd[i] - itd[0]));
                worstIld[i] = std::max(worstIld[i], std::abs(ild[i] - ild[0]));
            }
        }
        std::printf("    below %.0f Hz, %zu lateral directions: LS ITD within %.1f us of the set; MagLS differs from LS by at most "
                    "%.2f us / %.3f dB, MagLS+cov by %.2f us / %.3f dB\n",
                    lowHz, lateral.size(), lsItdError * 1e6, worstItd[1] * 1e6, worstIld[1], worstItd[2] * 1e6, worstIld[2]);
        std::snprintf(text, sizeof text, "order %u: ITD below the cut-on within 10 us of LS for both MagLS methods", order);
        check(worstItd[1] < 10e-6 && worstItd[2] < 10e-6, text);
        std::snprintf(text, sizeof text, "order %u: ILD below the cut-on within 0.3 dB of LS for both MagLS methods", order);
        check(worstIld[1] < 0.3 && worstIld[2] < 0.3, text);
    }

    // The engine takes the method from its description, rejects an unknown one, and builds every one.
    for (std::uint32_t method = 0; method <= 4; ++method) {
        ms_engine_desc d;
        ms_engine_desc_default(&d);
        check(d.binaural_decoder == MS_BINAURAL_DECODER_DEFAULT, "default description takes the default decoder");
        d.binaural_decoder = method;
        ms_engine* engine = nullptr;
        const ms_status created = ms_engine_create(&d, &engine);
        if (method > MS_BINAURAL_DECODER_MAGLS_COVARIANCE) {
            check(created == MS_ERR_INVALID_ARGUMENT, "an unknown binaural decoder is rejected");
            continue;
        }
        check(created == MS_OK, "engine created with the decoder");
        if (created != MS_OK) continue;
        ms_hrtf* sphere = nullptr;
        ms_hrtf_create_sphere(kRadius, kRate, &sphere);
        check(ms_engine_set_hrtf(engine, sphere) == MS_OK, "HRTF selected with the decoder");
        ms_hrtf_release(sphere);
        ms_engine_destroy(engine);
    }

    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
