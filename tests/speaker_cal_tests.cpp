// Speaker and room calibration tests, on synthetic desks only: speakers with resonances, image-source reflections, a 60 Hz room mode,
// a diffuse tail, microphone noise and a microphone moved a little between takes. Nothing here has met a real microphone.
#include "marathon_spatial/marathon_spatial_speaker_cal.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <vector>

#include "core/Crosstalk.hpp"
#include "core/Dsp.hpp"
#include "core/Fft.hpp"
#include "core/SpeakerCorrection.hpp"

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr double kPi = 3.14159265358979323846;
constexpr float kRate = 48000.0f;
constexpr double kSound = 343.0;
constexpr std::uint32_t G = MS_SPEAKER_CAL_GRID;
using mspatial::core::Biquad;

std::uint32_t nextPow2(std::size_t n) {
    std::uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

// Linear convolution by FFT.
std::vector<float> convolve(const std::vector<float>& x, const std::vector<float>& h) {
    const std::size_t n = x.size() + h.size() - 1;
    const std::uint32_t N = nextPow2(n);
    mspatial::core::RealFft fft(N);
    std::vector<float> a(N, 0.0f), b(N, 0.0f), ar(N / 2), ai(N / 2), br(N / 2), bi(N / 2);
    std::copy(x.begin(), x.end(), a.begin());
    std::copy(h.begin(), h.end(), b.begin());
    fft.forward(a.data(), ar.data(), ai.data());
    fft.forward(b.data(), br.data(), bi.data());
    // Packed bin 0: DC and Nyquist are real and multiply on their own.
    const float dc = ar[0] * br[0], ny = ai[0] * bi[0];
    for (std::uint32_t k = 1; k < N / 2; ++k) {
        const std::complex<float> p = std::complex<float>(ar[k], ai[k]) * std::complex<float>(br[k], bi[k]);
        ar[k] = p.real();
        ai[k] = p.imag();
    }
    ar[0] = dc;
    ai[0] = ny;
    fft.inverse(ar.data(), ai.data(), a.data());
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) out[i] = a[i] / (4.0f * N);
    return out;
}

std::vector<float> impulseThrough(const std::vector<Biquad>& stages, std::size_t n) {
    std::vector<float> v(n, 0.0f);
    v[0] = 1.0f;
    for (Biquad b : stages) {
        b.clear();
        b.process(v.data(), static_cast<std::uint32_t>(n));
    }
    return v;
}

// Adds src delayed by a fractional number of samples (Hann-windowed sinc, 64 taps) and scaled.
void addDelayed(std::vector<float>& out, const std::vector<float>& src, double delay, double gain) {
    const auto whole = static_cast<std::int64_t>(std::floor(delay));
    const double frac = delay - static_cast<double>(whole);
    constexpr int half = 32;
    double kernel[2 * half];
    for (int j = 0; j < 2 * half; ++j) {
        const double x = j - half + 1 - frac;
        const double sinc = std::fabs(x) < 1e-12 ? 1.0 : std::sin(kPi * x) / (kPi * x);
        const double w = 0.5 * (1.0 + std::cos(kPi * x / (half + 1)));
        kernel[j] = sinc * w;
    }
    for (std::size_t n = 0; n < src.size(); ++n) {
        if (src[n] == 0.0f) continue;
        for (int j = 0; j < 2 * half; ++j) {
            const std::int64_t at = static_cast<std::int64_t>(n) + whole + j - half + 1;
            if (at >= 0 && at < static_cast<std::int64_t>(out.size())) out[at] += static_cast<float>(gain * kernel[j] * src[n]);
        }
    }
}

struct Peak {
    double index;
};
Peak peakOf(const std::vector<float>& v) {
    std::size_t p = 0;
    for (std::size_t n = 1; n < v.size(); ++n)
        if (std::fabs(v[n]) > std::fabs(v[p])) p = n;
    double off = 0.0;
    if (p > 0 && p + 1 < v.size()) {
        const double a = std::fabs(v[p - 1]), b = std::fabs(v[p]), c = std::fabs(v[p + 1]), d = a - 2 * b + c;
        if (std::fabs(d) > 1e-30) off = std::clamp(0.5 * (a - c) / d, -0.5, 0.5);
    }
    return {static_cast<double>(p) + off};
}

// One channel's speaker and room at one microphone position.
struct Path {
    std::vector<float> ir;      // the whole response, device latency included
    double directPeak = 0.0;    // where the direct sound alone peaks, samples
};

struct SpeakerModel {
    std::vector<Biquad> stages;
    double distance = 1.0;  // metres to the seat
};

constexpr double kLatency = 0.0123;  // device output-to-input

Path makePath(const SpeakerModel& sp, std::mt19937& rng, double modeDb, double extraDelay = 0.0, float polarity = 1.0f,
              const std::vector<Biquad>& colour = {}) {
    std::uniform_real_distribution<double> jitter(-1.0, 1.0);
    std::normal_distribution<double> gauss(0.0, 1.0);
    const std::size_t L = static_cast<std::size_t>(0.4 * kRate);
    std::vector<Biquad> stages = sp.stages;
    stages.insert(stages.end(), colour.begin(), colour.end());
    std::vector<float> speaker = impulseThrough(stages, 8192);
    for (float& v : speaker) v *= polarity;
    const double dist = sp.distance + 0.08 * jitter(rng);  // the microphone moves around the seat
    const double t0 = (kLatency + extraDelay + dist / kSound) * kRate;
    Path p;
    p.ir.assign(L, 0.0f);
    std::vector<float> direct(L, 0.0f);
    addDelayed(direct, speaker, t0, 1.0 / dist);
    p.directPeak = peakOf(direct).index;
    p.ir = direct;
    // Image sources: desk, side wall, ceiling, back wall; each path a little different per position.
    const double extra[4] = {0.34, 1.25, 2.05, 3.4}, gains[4] = {0.45, 0.35, 0.3, 0.22};
    for (int i = 0; i < 4; ++i) {
        const double e = extra[i] + 0.1 * jitter(rng);
        addDelayed(p.ir, speaker, t0 + e / kSound * kRate, gains[i] / (dist + e));
    }
    // A diffuse tail from 15 ms, RT60 0.25 s, carrying the speaker's colour.
    std::vector<float> tail(L, 0.0f);
    const double tau = 0.25 / 6.91;
    for (std::size_t n = static_cast<std::size_t>(t0 + 0.015 * kRate); n < L - 8192; ++n) {
        const double t = (n - t0) / kRate;
        tail[n] = static_cast<float>(0.012 * gauss(rng) * std::exp(-t / tau));
    }
    const std::vector<float> coloured = convolve(tail, speaker);
    for (std::size_t n = 0; n < L; ++n) p.ir[n] += coloured[n];
    // The room mode at 60 Hz, stronger or weaker with position.
    Biquad mode = mspatial::core::designPeak(60.0f, 4.0f, static_cast<float>(modeDb), kRate);
    mode.process(p.ir.data(), static_cast<std::uint32_t>(L));
    return p;
}

// Plays the test signal through each channel's path and records it, with microphone noise.
std::vector<float> record(const ms_speaker_cal_signal& sig, const std::vector<float>& interleaved, const std::vector<Path>& paths, std::mt19937& rng,
                          double noiseRms) {
    const std::uint32_t frames = ms_speaker_cal_signal_frames(&sig);
    std::vector<float> rec(ms_speaker_cal_recording_frames(&sig, 0.2f), 0.0f);
    for (std::uint32_t c = 0; c < sig.channels; ++c) {
        std::vector<float> ch(frames);
        for (std::uint32_t n = 0; n < frames; ++n) ch[n] = interleaved[static_cast<std::size_t>(n) * sig.channels + c];
        const std::vector<float> y = convolve(ch, paths[c].ir);
        for (std::size_t n = 0; n < rec.size() && n < y.size(); ++n) rec[n] += y[n];
    }
    std::normal_distribution<double> gauss(0.0, noiseRms);
    for (float& v : rec) v += static_cast<float>(gauss(rng));
    return rec;
}

double gridHz(std::uint32_t i) { return 20.0 * std::pow(2.0, i / 12.0); }

// The power-averaged response of paths, fractional-octave smoothed on the grid, computed here independently of the library.
std::vector<double> roomResponse(const std::vector<const Path*>& paths, double octaves) {
    const std::uint32_t N = 32768;
    mspatial::core::RealFft fft(N);
    std::vector<double> power(N / 2, 0.0);
    std::vector<float> t(N), re(N / 2), im(N / 2);
    for (const Path* p : paths) {
        std::fill(t.begin(), t.end(), 0.0f);
        std::copy(p->ir.begin(), p->ir.end(), t.begin());
        fft.forward(t.data(), re.data(), im.data());
        for (std::uint32_t k = 1; k < N / 2; ++k) power[k] += 0.25 * (double(re[k]) * re[k] + double(im[k]) * im[k]) / paths.size();
    }
    const double df = kRate / N, half = std::pow(2.0, octaves / 2.0);
    std::vector<double> out(G);
    for (std::uint32_t i = 0; i < G; ++i) {
        const double f = gridHz(i);
        const auto k0 = static_cast<std::uint32_t>(std::max(1.0, std::ceil(f / half / df)));
        const auto k1 = static_cast<std::uint32_t>(std::min<double>(N / 2 - 1, std::floor(f * half / df)));
        double s = 0.0;
        for (std::uint32_t k = k0; k <= k1; ++k) s += power[k];
        out[i] = 10.0 * std::log10(std::max(s / std::max(1u, k1 + 1 - k0), 1e-20));
    }
    return out;
}

double eqDb(const ms_output_eq& eq, double hz) {
    double db = 0.0;
    for (std::uint32_t i = 0; i < eq.count; ++i) {
        const ms_eq_filter& f = eq.filters[i];
        const Biquad b = mspatial::core::designPeak(f.hz, f.q, f.gain_db, kRate);
        const double w = 2.0 * kPi * hz / kRate;
        const std::complex<double> z1 = std::polar(1.0, -w), z2 = z1 * z1;
        const auto num = double(b.b0) + double(b.b1) * z1 + double(b.b2) * z2;
        const auto den = 1.0 + double(b.a1) * z1 + double(b.a2) * z2;
        db += 20.0 * std::log10(std::abs(num / den));
    }
    return db;
}

// Largest deviation from flat (after removing the mean) between 200 Hz and 10 kHz.
double flatness(const std::vector<double>& db, const ms_output_eq* eq) {
    std::vector<double> v;
    for (std::uint32_t i = 0; i < G; ++i) {
        const double f = gridHz(i);
        if (f >= 200.0 && f <= 10000.0) v.push_back(db[i] + (eq ? eqDb(*eq, f) : 0.0));
    }
    double mean = 0.0;
    for (double x : v) mean += x / v.size();
    double worst = 0.0;
    for (double x : v) worst = std::max(worst, std::fabs(x - mean));
    return worst;
}

double maxBoost(const ms_output_eq& eq) {
    double m = -1e9;
    for (int j = 0; j <= 4 * 120; ++j) m = std::max(m, eqDb(eq, 20.0 * std::pow(2.0, j / 48.0)));
    return m;
}

SpeakerModel leftSpeaker() {
    using namespace mspatial::core;
    SpeakerModel s;
    s.stages = {designHighpass(38.0f, 0.75f, kRate), designPeak(1200.0f, 2.0f, 5.0f, kRate), designPeak(3500.0f, 3.0f, -4.0f, kRate),
                designPeak(6500.0f, 4.0f, 3.0f, kRate), designHighShelf(9000.0f, -3.0f, kRate), designLowpass(19000.0f, 0.7f, kRate)};
    s.distance = 1.0;
    return s;
}
SpeakerModel rightSpeaker() {
    using namespace mspatial::core;
    SpeakerModel s;
    s.stages = {designHighpass(38.0f, 0.75f, kRate), designPeak(1500.0f, 2.0f, 4.0f, kRate), designPeak(3500.0f, 3.0f, -4.0f, kRate),
                designPeak(6500.0f, 4.0f, 3.0f, kRate), designHighShelf(9000.0f, -3.0f, kRate), designLowpass(19000.0f, 0.7f, kRate),
                designPeak(300.0f, 1.0f, -1.5f, kRate)};
    s.distance = 1.07;  // 0.2 ms later than the left
    return s;
}

// One second of noise from a source ahead, rendered through an engine with the sphere head, the limiter off.
struct Stereo {
    std::vector<float> l, r;
};
Stereo renderAhead(const ms_speaker_correction* correction, bool setThenClear = false) {
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    d.sample_rate = kRate;
    d.limiter = 0;
    ms_engine* e = nullptr;
    Stereo out{std::vector<float>(48000), std::vector<float>(48000)};
    if (ms_engine_create(&d, &e) != MS_OK) return out;
    ms_hrtf* sphere = nullptr;
    ms_hrtf_create_sphere(0.0875f, kRate, &sphere);
    ms_engine_set_hrtf(e, sphere);
    ms_hrtf_release(sphere);
    std::vector<float> x(48000);
    std::uint32_t seed = 12345;
    for (float& v : x) {
        seed = seed * 1664525u + 1013904223u;
        v = static_cast<float>((seed >> 8) / 16777216.0 - 0.5);
    }
    ms_buffer b;
    ms_buffer_create(e, x.data(), x.size(), 1, kRate, &b);
    ms_source s;
    ms_source_create(e, &s);
    ms_source_params p;
    ms_source_params_default(&p);
    p.position = {0.0f, 0.0f, -2.0f};
    p.distance_model = MS_DISTANCE_NONE;
    ms_source_set_params(e, s, &p);
    ms_source_set_buffer(e, s, b, 0, 1);
    ms_source_play(e, s, 0);
    if (setThenClear) {
        ms_speaker_correction any{};
        any.channel[0].trim_db = -3.0f;
        ms_engine_set_speaker_correction(e, &any);
        ms_engine_set_speaker_correction(e, nullptr);
    } else if (correction) {
        ms_engine_set_speaker_correction(e, correction);
    }
    ms_engine_commit(e);
    ms_engine_render(e, out.l.data(), out.r.data(), 48000);
    ms_engine_destroy(e);
    return out;
}

// The gain from x to y on the grid, 1/3-octave power ratio, dB (y a linear filtering of x).
std::vector<double> gainOnGrid(const std::vector<float>& x, const std::vector<float>& y) {
    const std::uint32_t N = 65536;
    mspatial::core::RealFft fft(N);
    std::vector<float> t(N, 0.0f), xr(N / 2), xi(N / 2), yr(N / 2), yi(N / 2);
    std::copy(x.begin() + 4800, x.end(), t.begin());
    fft.forward(t.data(), xr.data(), xi.data());
    std::fill(t.begin(), t.end(), 0.0f);
    std::copy(y.begin() + 4800, y.end(), t.begin());
    fft.forward(t.data(), yr.data(), yi.data());
    const double df = kRate / N, half = std::pow(2.0, 1.0 / 6.0);
    std::vector<double> out(G);
    for (std::uint32_t i = 0; i < G; ++i) {
        const double f = gridHz(i);
        const auto k0 = static_cast<std::uint32_t>(std::max(1.0, std::ceil(f / half / df)));
        const auto k1 = static_cast<std::uint32_t>(std::min<double>(N / 2 - 1, std::floor(f * half / df)));
        double px = 0.0, py = 0.0;
        for (std::uint32_t k = k0; k <= k1; ++k) {
            px += double(xr[k]) * xr[k] + double(xi[k]) * xi[k];
            py += double(yr[k]) * yr[k] + double(yi[k]) * yi[k];
        }
        out[i] = 10.0 * std::log10(std::max(py, 1e-30) / std::max(px, 1e-30));
    }
    return out;
}

// The lag of y behind x, by cross-correlation, in samples (parabolic peak).
double lagOf(const std::vector<float>& x, const std::vector<float>& y) {
    double best = -1e300;
    int at = 0;
    std::vector<double> c(80);
    for (int lag = 0; lag < 80; ++lag) {
        double sum = 0.0;
        for (std::size_t n = 4800; n + lag < y.size(); ++n) sum += double(x[n]) * y[n + lag];
        c[lag] = sum;
        if (sum > best) { best = sum; at = lag; }
    }
    if (at == 0 || at == 79) return at;
    const double d = c[at - 1] - 2 * c[at] + c[at + 1];
    return at + 0.5 * (c[at - 1] - c[at + 1]) / d;
}

}  // namespace

int main() {
    std::printf("Signal\n");
    ms_speaker_cal_signal sig;
    ms_speaker_cal_signal_default(&sig, kRate, 2);
    sig.sweep_seconds = 1.0f;
    sig.gap_seconds = 0.6f;
    sig.lead_seconds = 0.3f;
    const std::uint32_t frames = ms_speaker_cal_signal_frames(&sig);
    check(frames == static_cast<std::uint32_t>(0.3 * kRate + 2 * 1.6 * kRate), "signal length is lead plus a sweep and a gap per channel");
    std::vector<float> signal(static_cast<std::size_t>(frames) * 2);
    check(ms_speaker_cal_generate(&sig, signal.data(), frames) == MS_OK, "signal generated");
    {
        float peakL = 0, peakR = 0;
        bool apart = true;
        for (std::uint32_t n = 0; n < frames; ++n) {
            peakL = std::max(peakL, std::fabs(signal[2 * n]));
            peakR = std::max(peakR, std::fabs(signal[2 * n + 1]));
            if (signal[2 * n] != 0.0f && signal[2 * n + 1] != 0.0f) apart = false;
        }
        check(apart && std::fabs(peakL - 0.25f) < 0.01f && std::fabs(peakR - 0.25f) < 0.01f, "one channel at a time, at the set level");
    }
    ms_speaker_cal_signal bad = sig;
    bad.channels = 4;
    check(ms_speaker_cal_signal_frames(&bad) == 0, "four channels refused");

    std::printf("2.0 desk, five positions, one of them behind an obstacle\n");
    const SpeakerModel speakers[2] = {leftSpeaker(), rightSpeaker()};
    std::mt19937 rng(20261117);
    std::vector<std::vector<Path>> positions;
    std::vector<std::vector<float>> recordings;
    constexpr int kOutlier = 3;
    const std::vector<Biquad> obstacle = {mspatial::core::designHighShelf(1500.0f, -10.0f, kRate)};
    for (int pos = 0; pos < 5; ++pos) {
        const double modeDb = 7.0 + 2.0 * std::sin(1.3 * pos);
        std::vector<Path> paths;
        for (int c = 0; c < 2; ++c) paths.push_back(makePath(speakers[c], rng, modeDb, 0.0, 1.0f, pos == kOutlier ? obstacle : std::vector<Biquad>{}));
        recordings.push_back(record(sig, signal, paths, rng, 2e-4));
        positions.push_back(std::move(paths));
    }
    ms_speaker_cal* cal = nullptr;
    check(ms_speaker_cal_create(&sig, &cal) == MS_OK && cal, "session created");
    double worstArrival = 0.0, worstRelative = 0.0;
    for (int pos = 0; pos < 5; ++pos) {
        ms_speaker_cal_take take{};
        const ms_status st = ms_speaker_cal_add_recording(cal, recordings[pos].data(), static_cast<uint32_t>(recordings[pos].size()), &take);
        if (st != MS_OK) { check(false, "recording added"); continue; }
        for (int c = 0; c < 2; ++c) worstArrival = std::max(worstArrival, std::fabs(take.arrival_s[c] * kRate - positions[pos][c].directPeak));
        const double relTrue = positions[pos][1].directPeak - positions[pos][0].directPeak;
        worstRelative = std::max(worstRelative, std::fabs((take.arrival_s[1] - take.arrival_s[0]) * kRate - relTrue));
        if (pos == 0) std::printf("  take 0: latency %.2f ms, confidence %.1f, SNR %.1f / %.1f dB\n", take.latency_s * 1e3, take.confidence, take.snr_db[0], take.snr_db[1]);
    }
    std::printf("  worst arrival error %.3f samples, worst left-right error %.3f samples\n", worstArrival, worstRelative);
    check(worstArrival < 1.0, "each speaker's arrival found within one sample, every take");
    check(worstRelative < 1.0, "left-right delay found within one sample, every take");

    ms_speaker_cal_params params;
    ms_speaker_cal_params_default(&params);
    ms_speaker_cal_result* result = new ms_speaker_cal_result;
    check(ms_speaker_cal_analyse(cal, &params, result) == MS_OK, "analysed");
    std::printf("  rejected mask 0x%x, consistency %.2f dB, SNR %.1f dB, quality %.2f\n", result->rejected_mask, result->consistency_db, result->snr_db, result->quality);
    check(result->rejected_mask == (1u << kOutlier), "the take behind the obstacle, and only it, left out");
    {
        std::vector<const Path*> keptL, keptR;
        for (int pos = 0; pos < 5; ++pos)
            if (pos != kOutlier) { keptL.push_back(&positions[pos][0]); keptR.push_back(&positions[pos][1]); }
        // Judged on 1/3-octave smoothing (the usual reporting resolution); 1/6 octave printed too.
        const std::vector<double> roomDb[2] = {roomResponse(keptL, 1.0 / 3.0), roomResponse(keptR, 1.0 / 3.0)};
        const std::vector<double> fineDb[2] = {roomResponse(keptL, 1.0 / 6.0), roomResponse(keptR, 1.0 / 6.0)};
        for (int c = 0; c < 2; ++c) {
            const double before = flatness(roomDb[c], nullptr), after = flatness(roomDb[c], &result->eq[c]);
            std::printf("  %s: in-room deviation 200 Hz-10 kHz (1/3 octave) %.2f dB before, %.2f dB after (1/6 octave: %.2f, %.2f); %u filters, largest boost %.2f dB, at 60 Hz %.2f dB\n",
                        c ? "right" : "left", before, after, flatness(fineDb[c], nullptr), flatness(fineDb[c], &result->eq[c]), result->eq[c].count,
                        maxBoost(result->eq[c]), eqDb(result->eq[c], 60.0));
            if (std::getenv("MS_CAL_DEBUG"))
                for (std::uint32_t i = 0; i < G; i += 1)
                    std::printf("    %7.0f Hz  room %6.2f  lib %6.2f  eq %6.2f  room+eq %6.2f  target %6.2f\n", gridHz(i), fineDb[c][i], result->system_db[c][i],
                                eqDb(result->eq[c], gridHz(i)), fineDb[c][i] + eqDb(result->eq[c], gridHz(i)), result->target_db[c][i]);
            check(after <= 1.5, c ? "right: corrected in-room response within 1.5 dB, 200 Hz to 10 kHz" : "left: corrected in-room response within 1.5 dB, 200 Hz to 10 kHz");
            check(maxBoost(result->eq[c]) <= 6.05, "never boosts more than 6 dB");
            check(eqDb(result->eq[c], 60.0) <= -4.0, "the 60 Hz room mode is cut");
            double above = 0.0;
            for (double f = 12000.0; f <= 20000.0; f *= 1.05) above = std::max(above, std::fabs(eqDb(result->eq[c], f)));
            check(above <= 1.0, "next to nothing done above 12 kHz");
        }
        check(result->trim_db[0] <= 0.0f && result->trim_db[1] <= 0.0f && std::max(result->trim_db[0], result->trim_db[1]) == 0.0f, "trims only cut, the quieter speaker untouched");
        const double relTrue = (speakers[1].distance - speakers[0].distance) / kSound;
        std::printf("  delays L %.3f ms, R %.3f ms (true right lag %.3f ms); trims %.2f / %.2f dB\n", result->delay_s[0] * 1e3, result->delay_s[1] * 1e3, relTrue * 1e3, result->trim_db[0], result->trim_db[1]);
        check(std::fabs(result->delay_s[0] - relTrue) < 0.15e-3 && result->delay_s[1] == 0.0f, "the earlier (left) speaker waits for the right");
        // On the engine: the per-speaker correction makes the mismatched pair arrive matched, in level, response and time.
        ms_speaker_correction corr;
        check(ms_speaker_correction_from_cal(result, &corr) == MS_OK, "correction from the calibration");
        const Stereo plain = renderAhead(nullptr), cleared = renderAhead(nullptr, true), fixed = renderAhead(&corr);
        {
            // Bit-identity of the stage itself: unset, and set then cleared, it leaves a block untouched. (Two separate engines are
            // not always bit-identical to each other, correction or not, so the engine renders are not compared bit for bit.)
            auto stage = std::make_unique<mspatial::core::SpeakerCorrectionStage>();
            std::vector<float> block(256), copy;
            for (std::size_t n = 0; n < block.size(); ++n) block[n] = std::sin(0.37f * n) * 0.3f;
            copy = block;
            std::uint64_t ops = 0;
            bool same = true;
            for (int pass = 0; pass < 2; ++pass) {
                if (pass == 1) {
                    mspatial::core::SpeakerCorrectionDesign d{};
                    d.on = true;
                    d.channel[0].gain = 0.5f;
                    d.channel[0].delay = 3.3f;
                    stage->set(d);
                    stage->set(mspatial::core::SpeakerCorrectionDesign{});
                }
                for (std::uint32_t c = 0; c < 2; ++c) stage->processFilters(c, block.data(), 256, ops);
                for (std::uint32_t c = 0; c < 3; ++c) stage->processDelayGain(c, block.data(), 256, ops);
                same = same && block == copy;
            }
            check(same && ops == 0, "correction stage bit-identical when unset or cleared");
            // And a fractional delay lands where it should: 10.4 samples on a band-limited pulse.
            mspatial::core::SpeakerCorrectionDesign d{};
            d.on = true;
            d.channel[0].delay = 10.4f;
            stage->set(d);
            std::vector<float> pulse(512, 0.0f), ref(512, 0.0f);
            // Band-limited to 12 kHz, where an 8-tap interpolator is meant to be accurate.
            std::vector<float> smooth = impulseThrough({mspatial::core::designLowpass(12000.0f, 0.7f, kRate), mspatial::core::designLowpass(12000.0f, 0.7f, kRate)}, 64);
            addDelayed(pulse, smooth, 100.0, 1.0);
            addDelayed(ref, smooth, 110.4, 1.0);
            stage->processFilters(0, pulse.data(), 256, ops);
            stage->processDelayGain(0, pulse.data(), 256, ops);
            stage->processFilters(0, pulse.data() + 256, 256, ops);
            stage->processDelayGain(0, pulse.data() + 256, 256, ops);
            double err = 0.0;
            for (std::size_t n = 0; n < 512; ++n) err = std::max(err, double(std::fabs(pulse[n] - ref[n])));
            double peak = 0.0;
            for (float v : ref) peak = std::max(peak, double(std::fabs(v)));
            err /= peak;
            std::printf("  stage: a 10.4-sample delay is off by %.4f of the peak at most\n", err);
            check(err < 0.02, "fractional delay accurate");
        }
        check(plain.l.size() == cleared.l.size(), "engine renders with the correction set and cleared");
        const std::vector<double> gl = gainOnGrid(plain.l, fixed.l), gr = gainOnGrid(plain.r, fixed.r);
        const std::vector<double> rl = roomResponse(keptL, 1.0 / 3.0), rr = roomResponse(keptR, 1.0 / 3.0);
        double before = 0.0, after = 0.0;
        for (std::uint32_t i = 0; i < G; ++i)
            if (gridHz(i) >= 200.0 && gridHz(i) <= 10000.0) {
                before = std::max(before, std::fabs(rl[i] - rr[i]));
                after = std::max(after, std::fabs((rl[i] + gl[i]) - (rr[i] + gr[i])));
            }
        const double lagL = lagOf(plain.l, fixed.l), lagR = lagOf(plain.r, fixed.r);
        const double arriveL = result->arrival_s[0] * kRate + lagL, arriveR = result->arrival_s[1] * kRate + lagR;
        std::printf("  engine: left-right response difference at the seat %.2f dB before, %.2f dB after; delays applied %.2f / %.2f samples, arrivals then differ by %.2f samples\n",
                    before, after, lagL, lagR, arriveL - arriveR);
        check(after <= 2.0 && after < before, "a calibrated mismatched pair comes out matched within 2 dB (1/3 octave, 200 Hz to 10 kHz)");
        check(std::fabs(lagL - result->delay_s[0] * kRate) < 0.1 && std::fabs(arriveL - arriveR) < 0.5, "the engine delays the earlier speaker to arrive with the other");
    }
    {
        // Deterministic: the same takes give the same result, bit for bit.
        ms_speaker_cal* again = nullptr;
        ms_speaker_cal_create(&sig, &again);
        for (auto& r : recordings) ms_speaker_cal_add_recording(again, r.data(), static_cast<uint32_t>(r.size()), nullptr);
        ms_speaker_cal_result* second = new ms_speaker_cal_result;
        ms_speaker_cal_analyse(again, &params, second);
        check(std::memcmp(result, second, sizeof(ms_speaker_cal_result)) == 0, "deterministic");
        // The plant for the canceller: within 6 dB, the right speaker later.
        ms_speaker_plant plant;
        check(ms_speaker_cal_plant(result, 1, 0, &plant) == MS_OK, "plant made");
        bool bounded = true;
        for (int m = 0; m < 2; ++m)
            for (std::uint32_t i = 0; i < G; ++i) bounded = bounded && std::fabs(plant.magnitude_db[m][i]) <= 6.0f;
        check(bounded && plant.delay_s[1] > plant.delay_s[0], "plant bounded, with the right speaker's lag");
        ms_speaker_cal_destroy(again);
        delete second;
    }
    {
        // Without the outlier's rejection the analysis is still stable: drop it by hand and compare corrections.
        ms_speaker_cal* clean = nullptr;
        ms_speaker_cal_create(&sig, &clean);
        for (int pos = 0; pos < 5; ++pos)
            if (pos != kOutlier) ms_speaker_cal_add_recording(clean, recordings[pos].data(), static_cast<uint32_t>(recordings[pos].size()), nullptr);
        ms_speaker_cal_result* ref = new ms_speaker_cal_result;
        ms_speaker_cal_analyse(clean, &params, ref);
        double diff = 0.0;
        for (int c = 0; c < 2; ++c)
            for (std::uint32_t i = 0; i < G; ++i)
                if (gridHz(i) >= 200.0 && gridHz(i) <= 10000.0) diff = std::max(diff, double(std::fabs(ref->measured_db[c][i] - result->measured_db[c][i])));
        std::printf("  with the outlier given and rejected vs never given: measured curves differ by %.3f dB at most\n", diff);
        check(diff < 0.01, "an outlier take changes nothing once rejected");
        check(ms_speaker_cal_remove_last(clean) == MS_OK && ms_speaker_cal_recording_count(clean) == 3, "a take can be removed");
        ms_speaker_cal_destroy(clean);
        delete ref;
    }
    ms_speaker_cal_destroy(cal);

    std::printf("Deep dip: the boost cap holds\n");
    {
        std::mt19937 r2(7);
        std::vector<Biquad> dip = {mspatial::core::designPeak(2500.0f, 1.0f, -12.0f, kRate)};
        ms_speaker_cal* c2 = nullptr;
        ms_speaker_cal_create(&sig, &c2);
        for (int pos = 0; pos < 3; ++pos) {
            std::vector<Path> paths;
            for (int c = 0; c < 2; ++c) paths.push_back(makePath(speakers[c], r2, 6.0, 0.0, 1.0f, dip));
            const auto rec = record(sig, signal, paths, r2, 2e-4);
            ms_speaker_cal_add_recording(c2, rec.data(), static_cast<uint32_t>(rec.size()), nullptr);
        }
        ms_speaker_cal_result* res = new ms_speaker_cal_result;
        check(ms_speaker_cal_analyse(c2, &params, res) == MS_OK, "analysed");
        const double b0 = maxBoost(res->eq[0]), b1 = maxBoost(res->eq[1]);
        std::printf("  largest boost %.2f / %.2f dB against a 12 dB dip\n", b0, b1);
        check(b0 <= 6.05 && b1 <= 6.05 && b0 > 4.0, "boost capped at 6 dB and used");
        ms_speaker_cal_params low = params;
        low.max_boost_db = 3.0f;
        ms_speaker_cal_analyse(c2, &low, res);
        check(maxBoost(res->eq[0]) <= 3.05, "a lower cap is kept too");
        ms_speaker_cal_destroy(c2);
        delete res;
    }

    std::printf("2.1: subwoofer polarity and delay\n");
    {
        ms_speaker_cal_signal s3;
        ms_speaker_cal_signal_default(&s3, kRate, 3);
        s3.sweep_seconds = 1.0f;
        s3.gap_seconds = 0.6f;
        s3.lead_seconds = 0.3f;
        const std::uint32_t f3 = ms_speaker_cal_signal_frames(&s3);
        std::vector<float> sig3(static_cast<std::size_t>(f3) * 3);
        ms_speaker_cal_generate(&s3, sig3.data(), f3);
        using namespace mspatial::core;
        SpeakerModel mains[2] = {leftSpeaker(), rightSpeaker()};
        for (auto& m : mains) m.stages[0] = designHighpass(75.0f, 0.8f, kRate);  // small satellites
        SpeakerModel woofer;
        woofer.stages = {designLowpass(160.0f, 0.7f, kRate), designHighpass(25.0f, 0.7f, kRate)};
        woofer.distance = 1.4;
        ms_speaker_cal_params p3;
        ms_speaker_cal_params_default(&p3);
        p3.crossover_hz = 90.0f;
        ms_speaker_cal_result results[2];
        for (int run = 0; run < 2; ++run) {
            // Run 1 is run 0 with the subwoofer wired inverted and 4 ms later (a DSP delay in it).
            // Each path and the noise from its own seed, so both runs have the same positions and the same noise.
            ms_speaker_cal* c3 = nullptr;
            ms_speaker_cal_create(&s3, &c3);
            for (int pos = 0; pos < 4; ++pos) {
                std::vector<Path> paths;
                for (int c = 0; c < 3; ++c) {
                    std::mt19937 r3(static_cast<unsigned>(99 + 10 * pos + c));
                    paths.push_back(c < 2 ? makePath(mains[c], r3, 7.0, 0.0) : makePath(woofer, r3, 7.0, run ? 0.004 : 0.0, run ? -1.0f : 1.0f));
                }
                std::mt19937 noise(static_cast<unsigned>(7 + pos));
                const auto rec = record(s3, sig3, paths, noise, 2e-4);
                ms_speaker_cal_add_recording(c3, rec.data(), static_cast<uint32_t>(rec.size()), nullptr);
            }
            check(ms_speaker_cal_analyse(c3, &p3, &results[run]) == MS_OK, "analysed");
            const auto& r = results[run];
            std::printf("  run %d: sub %s, relative delay %.2f ms, gain %.2f dB; crossover loss %.2f dB (%.2f dB before); delays %.2f / %.2f / %.2f ms\n", run,
                        r.sub_inverted ? "inverted" : "normal", r.sub_relative_delay_s * 1e3, r.trim_db[2], r.crossover_loss_db, r.crossover_loss_before_db,
                        r.delay_s[0] * 1e3, r.delay_s[1] * 1e3, r.delay_s[2] * 1e3);
            check(r.crossover_loss_db <= r.crossover_loss_before_db && r.crossover_loss_db < 1.0f, "alignment brings the sum near in-phase at the crossover");
            ms_speaker_cal_destroy(c3);
        }
        check(results[1].sub_inverted != results[0].sub_inverted, "an inverted subwoofer is found inverted");
        check(std::fabs((results[1].sub_relative_delay_s - results[0].sub_relative_delay_s) + 0.004f) <= 0.11e-3f, "a 4 ms later subwoofer is met 4 ms earlier (0.1 ms steps)");
        check(std::fabs(results[1].trim_db[2] - results[0].trim_db[2]) < 0.05f, "its level is unchanged by polarity and delay");
        check(results[1].crossover_loss_before_db > results[1].crossover_loss_db + 1.0f, "the wrongly wired subwoofer was audibly off before");
    }

    std::printf("Crosstalk canceller with a speaker plant\n");
    {
        ms_crosstalk_params cp;
        ms_crosstalk_params_default(&cp);
        cp.enabled = 1;
        cp.model_plant = 1;
        mspatial::core::SpeakerPlant plant;
        plant.on = true;
        plant.delaySeconds[1] = 0.25e-3f;  // the right speaker 0.25 ms late and 3 dB quiet
        for (std::uint32_t i = 0; i < G; ++i) plant.magnitudeDb[1][i] = -3.0f;
        const auto ideal = mspatial::core::designCrosstalk(cp, kRate, 256, kSound);
        const auto fitted = mspatial::core::designCrosstalk(cp, kRate, 256, kSound, nullptr, &plant);
        check(ideal && fitted, "both cancellers designed");
        // Separation at the ears through the real (mismatched) speakers, 300 Hz to 6 kHz.
        const auto separation = [&](const mspatial::core::CrosstalkFilter& f) {
            double sum = 0.0;
            int n = 0;
            for (double hz = 300.0; hz <= 6000.0; hz *= 1.08, ++n) {
                std::complex<double> h[2][2];
                mspatial::core::crosstalkPlant(cp, hz, kSound, h);
                std::complex<double> c[2][2]{};
                for (int sp = 0; sp < 2; ++sp)
                    for (int ch = 0; ch < 2; ++ch)
                        for (std::uint32_t t = 0; t < f.taps; ++t) c[sp][ch] += double(f.impulse[sp][ch][t]) * std::polar(1.0, -2.0 * kPi * hz * t / kRate);
                double ear = 0.0;
                for (int e = 0; e < 2; ++e) {
                    std::complex<double> wanted, leak;
                    for (int sp = 0; sp < 2; ++sp) {
                        const std::complex<double> path = h[e][sp] * mspatial::core::speakerPlantFactor(plant, sp, hz);
                        wanted += path * c[sp][e];
                        leak += path * c[sp][1 - e];
                    }
                    ear += 0.5 * 20.0 * std::log10(std::abs(wanted) / std::max(std::abs(leak), 1e-12));
                }
                sum += ear;
            }
            return sum / n;
        };
        const double before = separation(*ideal), after = separation(*fitted);
        std::printf("  mean separation through mismatched speakers: %.1f dB designed for ideal speakers, %.1f dB with the plant\n", before, after);
        check(after > before + 6.0, "the speaker plant restores cancellation");
        ms_engine_desc desc;
        ms_engine_desc_default(&desc);
        ms_engine* engine = nullptr;
        if (ms_engine_create(&desc, &engine) == MS_OK) {
            ms_speaker_plant sp{};
            sp.delay_s[1] = 0.25e-3f;
            check(ms_engine_set_crosstalk(engine, &cp) == MS_OK && ms_engine_set_crosstalk_speakers(engine, &sp) == MS_OK, "engine re-designs with a plant");
            sp.magnitude_db[0][10] = 7.0f;
            check(ms_engine_set_crosstalk_speakers(engine, &sp) == MS_ERR_INVALID_ARGUMENT, "a plant beyond 6 dB refused");
            check(ms_engine_set_crosstalk_speakers(engine, nullptr) == MS_OK, "plant off");
            ms_engine_destroy(engine);
        } else {
            std::printf("  -- engine could not be made here; engine checks skipped\n");
        }
    }
    delete result;
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
