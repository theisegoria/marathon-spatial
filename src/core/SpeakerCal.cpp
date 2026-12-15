// SPDX-License-Identifier: Apache-2.0
// Speaker and room calibration for 2.0 and 2.1 desks. See marathon_spatial_speaker_cal.h.
//
// Measurement: an exponential sweep per channel (Farina, AES 2000), the recording aligned by GCC-PHAT (ms_latency_estimate) and each
// channel's impulse response recovered by regularised spectral division by its sweep. A long window gives the in-room response, a 5 ms
// one the direct sound. Several microphone positions are averaged in power (the moving-microphone method), after dropping a take whose
// shape disagrees with the median of the others.
//
// Correction: a minimum-phase parametric EQ fitted to the smoothed in-room response against a target, as commercial single-microphone
// systems do it: boosts capped (6 dB at most), barely any boost in the room-mode region where nulls are positional, no boost below the
// speaker's own roll-off, and nothing above 10 kHz. Boosts are judged on the 1/3-octave response so a narrow dip is never filled.
// 2.1: the subwoofer's level comes from its own band against the target; its polarity and delay (0.1 ms steps) are chosen to bring the
// summed response around the crossover closest to a perfectly in-phase sum, through the engine's own Linkwitz-Riley split.
#include "marathon_spatial/marathon_spatial_speaker_cal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <memory>
#include <new>
#include <vector>

#include "Dsp.hpp"
#include "Engine.hpp"
#include "Fft.hpp"
#include "marathon_spatial/marathon_spatial_latency.h"

namespace {

using Complex = std::complex<double>;
constexpr double kPi = 3.14159265358979323846;
constexpr std::uint32_t G = MS_SPEAKER_CAL_GRID;
constexpr std::uint32_t C = MS_SPEAKER_CAL_MAX_CHANNELS;

double gridHz(double i) { return 20.0 * std::pow(2.0, i / 12.0); }
double toDb(double power) { return 10.0 * std::log10(std::max(power, 1e-20)); }
std::uint32_t nextPow2(std::uint64_t n) {
    std::uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    const std::size_t n = v.size();
    return n % 2 ? v[n / 2] : 0.5 * (v[n / 2 - 1] + v[n / 2]);
}

bool validSignal(const ms_speaker_cal_signal& s) {
    if (!(s.sample_rate >= 8000.0f && s.sample_rate <= 192000.0f) || (s.channels != 2 && s.channels != 3)) return false;
    if (!(s.sweep_seconds >= 0.25f && s.sweep_seconds <= 10.0f) || !(s.gap_seconds >= 0.3f && s.gap_seconds <= 5.0f)) return false;
    if (!(s.lead_seconds >= 0.1f && s.lead_seconds <= 5.0f) || !(s.low_hz >= 10.0f && s.low_hz <= 200.0f)) return false;
    if (!(s.high_hz > 2.0f * s.low_hz && s.high_hz <= 0.45f * s.sample_rate)) return false;
    if (s.channels == 3 && !(s.sub_high_hz >= 100.0f && s.sub_high_hz <= s.high_hz && s.sub_high_hz > 2.0f * s.low_hz)) return false;
    return s.level >= 0.01f && s.level <= 1.0f;
}

struct Layout {
    std::uint32_t lead = 0, sweep = 0, gap = 0, frames = 0;
    std::uint32_t start(std::uint32_t channel) const { return lead + channel * (sweep + gap); }
};

Layout layoutOf(const ms_speaker_cal_signal& s) {
    Layout l;
    l.lead = static_cast<std::uint32_t>(std::lround(s.lead_seconds * s.sample_rate));
    l.sweep = static_cast<std::uint32_t>(std::lround(s.sweep_seconds * s.sample_rate));
    l.gap = static_cast<std::uint32_t>(std::lround(s.gap_seconds * s.sample_rate));
    l.frames = l.lead + s.channels * (l.sweep + l.gap);
    return l;
}

void makeSweep(const ms_speaker_cal_signal& s, bool sub, std::vector<float>& out) {
    const Layout l = layoutOf(s);
    out.assign(l.sweep, 0.0f);
    ms_latency_chirp(s.sample_rate, s.low_hz, sub ? s.sub_high_hz : s.high_hz, l.sweep, out.data());
    for (float& v : out) v *= s.level / 0.5f;  // the chirp peaks at 0.5
}

// Fractional-octave smoothing of a power spectrum (bins spaced df apart) onto the calibration grid, in dB.
void smoothToGrid(const std::vector<double>& power, double df, double octaves, float* out) {
    std::vector<double> prefix(power.size() + 1, 0.0);
    for (std::size_t k = 0; k < power.size(); ++k) prefix[k + 1] = prefix[k] + power[k];
    const double half = std::pow(2.0, octaves / 2.0);
    for (std::uint32_t i = 0; i < G; ++i) {
        const double f = gridHz(i);
        const auto last = static_cast<double>(power.size() - 1);
        const double lo = std::clamp(f / half / df, 1.0, last), hi = std::clamp(f * half / df, 1.0, last);
        const auto k0 = static_cast<std::size_t>(std::ceil(lo)), k1 = static_cast<std::size_t>(std::floor(hi));
        double mean;
        if (k1 >= k0) {
            mean = (prefix[k1 + 1] - prefix[k0]) / static_cast<double>(k1 + 1 - k0);
        } else {
            const double x = std::clamp(f / df, 0.0, last);
            const auto k = std::min(static_cast<std::size_t>(x), power.size() - 2);
            const double t = x - static_cast<double>(k);
            mean = (1.0 - t) * power[k] + t * power[k + 1];
        }
        out[i] = static_cast<float>(toDb(mean));
    }
}

// The magnitude of a parametric filter at hz, as the engine builds it (Dsp.cpp's cookbook peak).
double filterDb(const ms_eq_filter& f, double hz, double rate) {
    const mspatial::core::Biquad b = mspatial::core::designPeak(f.hz, f.q, f.gain_db, static_cast<float>(rate));
    const double w = 2.0 * kPi * hz / rate;
    const Complex z1 = std::polar(1.0, -w), z2 = z1 * z1;
    const Complex num = static_cast<double>(b.b0) + static_cast<double>(b.b1) * z1 + static_cast<double>(b.b2) * z2;
    const Complex den = 1.0 + static_cast<double>(b.a1) * z1 + static_cast<double>(b.a2) * z2;
    return 20.0 * std::log10(std::max(std::abs(num / den), 1e-10));
}

// The fit's problem on the grid: desired correction, weights and bounds per point.
struct Problem {
    std::array<double, G> desired{}, weight{}, upper{}, lower{};
    double hardBoost = 6.0;  // never above this anywhere
    double minHz = 20.0, maxHz = 20000.0;
};

class PeakFitter {
public:
    PeakFitter(const Problem& p, double rate, const std::array<double, G>& base) : p_(p), rate_(rate), base_(base) {}

    // Adds up to count filters, greedily at the worst error, each followed by a joint refinement of all the filters this fitter owns.
    void fit(std::uint32_t count) {
        for (std::uint32_t n = 0; n < count; ++n) {
            const auto total = sum();
            std::uint32_t worst = G;
            double worstErr = 0.4;  // dB: below this, stop
            for (std::uint32_t i = 0; i < G; ++i) {
                if (p_.weight[i] < 0.99) continue;
                const double e = p_.desired[i] - total[i];
                // A boost is only worth a filter where it is allowed.
                const double room = e > 0.0 ? std::min(e, p_.upper[i] - total[i]) : std::max(e, p_.lower[i] - total[i]);
                if (std::fabs(room) > worstErr) { worstErr = std::fabs(room); worst = i; }
            }
            if (worst == G) break;
            const double e = p_.desired[worst] - total[worst];
            const double gain = e > 0.0 ? std::min(e, p_.upper[worst] - total[worst]) : std::max(e, p_.lower[worst] - total[worst]);
            // The width: out to where the error falls to half, either side.
            std::uint32_t lo = worst, hi = worst;
            while (lo > 0 && (p_.desired[lo - 1] - total[lo - 1]) * e > 0.5 * e * e) --lo;
            while (hi + 1 < G && (p_.desired[hi + 1] - total[hi + 1]) * e > 0.5 * e * e) ++hi;
            const double bw = std::max(1.0, static_cast<double>(hi - lo + 1)) / 12.0;  // octaves
            const double q = std::sqrt(std::pow(2.0, bw)) / (std::pow(2.0, bw) - 1.0);
            ms_eq_filter f{MS_EQ_PEAK, static_cast<float>(clampHz(gridHz(worst))), static_cast<float>(gain), static_cast<float>(clampQ(q, gain))};
            filters_.push_back(f);
            responses_.push_back(response(f));
            refine();
        }
        refine();
    }

    const std::vector<ms_eq_filter>& filters() const { return filters_; }

    std::array<double, G> sum() const {
        std::array<double, G> s = base_;
        for (const auto& r : responses_)
            for (std::uint32_t i = 0; i < G; ++i) s[i] += r[i];
        return s;
    }

    // Holds the total under the hard boost cap on a grid four times finer, scaling down boosting filters if it must.
    void enforceCap(const std::vector<ms_eq_filter>& baseFilters) {
        for (int round = 0; round < 40; ++round) {
            double peak = -1e9;
            for (std::uint32_t j = 0; j < 4 * (G - 1) + 1; ++j) {
                const double hz = gridHz(j / 4.0);
                double t = 0.0;
                for (const auto& f : baseFilters) t += filterDb(f, hz, rate_);
                for (const auto& f : filters_) t += filterDb(f, hz, rate_);
                peak = std::max(peak, t);
            }
            if (peak <= p_.hardBoost - 0.02) break;
            for (std::size_t k = 0; k < filters_.size(); ++k)
                if (filters_[k].gain_db > 0.0f) {
                    filters_[k].gain_db *= 0.9f;
                    responses_[k] = response(filters_[k]);
                }
        }
    }

private:
    double clampHz(double hz) const { return std::clamp(hz, std::max(20.0, p_.minHz * 0.8), std::min(0.45 * rate_, p_.maxHz * 1.25)); }
    static double clampQ(double q, double gain) { return std::clamp(q, 0.4, gain > 0.0 ? 4.0 : 8.0); }

    std::array<double, G> response(const ms_eq_filter& f) const {
        std::array<double, G> r{};
        for (std::uint32_t i = 0; i < G; ++i) r[i] = filterDb(f, gridHz(i), rate_);
        return r;
    }

    double cost(const std::array<double, G>& total) const {
        double j = 0.0;
        for (std::uint32_t i = 0; i < G; ++i) {
            const double e = p_.desired[i] - total[i];
            const double over = std::max(0.0, total[i] - p_.upper[i]), under = std::max(0.0, p_.lower[i] - total[i]);
            j += p_.weight[i] * e * e + 50.0 * (over * over + under * under);
        }
        return j;
    }

    // Coordinate search over each filter's gain, centre and Q, with shrinking steps.
    void refine() {
        if (filters_.empty()) return;
        auto total = sum();
        double best = cost(total);
        double stepDb = 1.0, stepOct = 1.0 / 12.0, stepQ = 1.25;
        for (int pass = 0; pass < 96; ++pass) {
            bool improved = false;
            for (std::size_t k = 0; k < filters_.size(); ++k) {
                for (int param = 0; param < 3; ++param)
                    for (int sign : {1, -1}) {
                        ms_eq_filter f = filters_[k];
                        if (param == 0) f.gain_db = static_cast<float>(std::clamp(f.gain_db + sign * stepDb, -24.0, p_.hardBoost));
                        if (param == 1) f.hz = static_cast<float>(clampHz(f.hz * std::pow(2.0, sign * stepOct)));
                        if (param == 2) f.q = static_cast<float>(clampQ(sign > 0 ? f.q * stepQ : f.q / stepQ, f.gain_db));
                        const auto r = response(f);
                        auto trial = total;
                        for (std::uint32_t i = 0; i < G; ++i) trial[i] += r[i] - responses_[k][i];
                        const double c = cost(trial);
                        if (c < best - 1e-9) {
                            best = c;
                            total = trial;
                            filters_[k] = f;
                            responses_[k] = r;
                            improved = true;
                        }
                    }
            }
            if (!improved) {
                stepDb *= 0.5;
                stepOct *= 0.5;
                stepQ = std::sqrt(stepQ);
                if (stepDb < 0.02) break;
            }
        }
    }

    const Problem& p_;
    double rate_;
    std::array<double, G> base_;
    std::vector<ms_eq_filter> filters_;
    std::vector<std::array<double, G>> responses_;
};

// The target shape before its level is set, dB.
double targetShape(const ms_speaker_cal_params& p, double hz) {
    double db = p.tilt_db_per_octave * std::log2(hz / 1000.0);
    if (p.target == MS_SPEAKER_CAL_TARGET_IN_ROOM) {
        // Library data: a bass rise and a gentle fall above 1 kHz, log-linear between points.
        static constexpr double pts[][2] = {{20, 4.5}, {60, 4.0}, {100, 3.2}, {200, 1.5}, {400, 0.5}, {1000, 0.0},
                                            {3000, -1.4}, {10000, -3.0}, {20000, -4.2}};
        constexpr int n = sizeof(pts) / sizeof(pts[0]);
        if (hz <= pts[0][0]) db += pts[0][1];
        else if (hz >= pts[n - 1][0]) db += pts[n - 1][1];
        else
            for (int i = 0; i + 1 < n; ++i)
                if (hz < pts[i + 1][0]) {
                    const double t = std::log(hz / pts[i][0]) / std::log(pts[i + 1][0] / pts[i][0]);
                    db += pts[i][1] + t * (pts[i + 1][1] - pts[i][1]);
                    break;
                }
    }
    return db;
}

bool validParams(const ms_speaker_cal_params& p) {
    if (p.target != MS_SPEAKER_CAL_TARGET_FLAT && p.target != MS_SPEAKER_CAL_TARGET_IN_ROOM) return false;
    if (!(p.tilt_db_per_octave >= -1.5f && p.tilt_db_per_octave <= 0.5f)) return false;
    if (!(p.smoothing_octaves >= 1.0f / 6.0f - 1e-4f && p.smoothing_octaves <= 1.0f / 3.0f + 1e-4f)) return false;
    if (!(p.max_boost_db >= 0.0f && p.max_boost_db <= 6.0f) || !(p.modal_hz >= 80.0f && p.modal_hz <= 400.0f)) return false;
    if (!(p.modal_boost_db >= 0.0f && p.modal_boost_db <= 3.0f) || !(p.max_cut_db >= 3.0f && p.max_cut_db <= 20.0f)) return false;
    if (!(p.max_hz >= 2000.0f && p.max_hz <= 20000.0f) || !(p.crossover_hz >= 40.0f && p.crossover_hz <= 300.0f)) return false;
    return p.max_filters >= 1 && p.max_filters <= MS_MAX_OUTPUT_EQ;
}

// Fourth-order Linkwitz-Riley at fc, as the engine's split: two Butterworth sections each side, in phase.
Complex lr4Low(double hz, double fc) {
    const Complex s(0.0, hz / fc), b = 1.0 / (s * s + std::sqrt(2.0) * s + 1.0);
    return b * b;
}
Complex lr4High(double hz, double fc) {
    const Complex s(0.0, hz / fc), b = s * s / (s * s + std::sqrt(2.0) * s + 1.0);
    return b * b;
}

}  // namespace

struct ms_speaker_cal {
    struct Take {
        float latency = 0, confidence = 0;
        float arrival[C]{}, snr[C]{};
        std::vector<std::complex<float>> room[C];  // bins 0..NF/2, phase relative to the take's latency
        float directDb[C][G]{};
    };
    ms_speaker_cal_signal signal{};
    Layout layout;
    std::uint32_t pre = 0;        // samples kept before the latency anchor in each channel's segment
    std::uint32_t segment = 0;    // samples per channel's segment
    std::uint32_t N = 0;          // deconvolution FFT size
    std::uint32_t roomFrames = 0; // the in-room window
    std::uint32_t NF = 0;         // its FFT size
    std::vector<float> reference;                 // the lead and the left sweep, for GCC-PHAT
    std::vector<float> sweepRe[2], sweepIm[2];    // the sweeps' spectra at N: mains, subwoofer
    float sweepFloor[2]{};
    std::vector<Take> takes;
};

extern "C" void ms_speaker_cal_signal_default(ms_speaker_cal_signal* s, float rate, uint32_t channels) {
    if (!s) return;
    *s = ms_speaker_cal_signal{};
    s->sample_rate = rate;
    s->channels = channels;
    s->sweep_seconds = 2.0f;
    s->gap_seconds = 1.0f;
    s->lead_seconds = 0.5f;
    s->low_hz = 20.0f;
    s->high_hz = std::min(20000.0f, 0.45f * rate);
    s->sub_high_hz = std::min(2000.0f, s->high_hz);
    s->level = 0.25f;
}

extern "C" uint32_t ms_speaker_cal_signal_frames(const ms_speaker_cal_signal* s) {
    return s && validSignal(*s) ? layoutOf(*s).frames : 0;
}

extern "C" uint32_t ms_speaker_cal_recording_frames(const ms_speaker_cal_signal* s, float maxLatency) {
    const uint32_t frames = ms_speaker_cal_signal_frames(s);
    if (!frames) return 0;
    if (!(maxLatency > 0.0f)) maxLatency = 0.5f;
    return frames + static_cast<uint32_t>(std::ceil(std::min(maxLatency, 5.0f) * s->sample_rate));
}

extern "C" ms_status ms_speaker_cal_generate(const ms_speaker_cal_signal* s, float* out, uint32_t frames) {
    if (!s || !out || !validSignal(*s) || frames != layoutOf(*s).frames) return MS_ERR_INVALID_ARGUMENT;
    const Layout l = layoutOf(*s);
    std::vector<float> sweep[2];
    makeSweep(*s, false, sweep[0]);
    if (s->channels == 3) makeSweep(*s, true, sweep[1]);
    std::fill(out, out + static_cast<std::size_t>(frames) * s->channels, 0.0f);
    for (uint32_t c = 0; c < s->channels; ++c) {
        const std::vector<float>& w = sweep[c == 2 ? 1 : 0];
        for (uint32_t n = 0; n < l.sweep; ++n) out[static_cast<std::size_t>(l.start(c) + n) * s->channels + c] = w[n];
    }
    return MS_OK;
}

extern "C" ms_status ms_speaker_cal_create(const ms_speaker_cal_signal* s, ms_speaker_cal** out) {
    if (!out) return MS_ERR_INVALID_ARGUMENT;
    *out = nullptr;
    if (!s || !validSignal(*s)) return MS_ERR_INVALID_ARGUMENT;
    auto cal = std::unique_ptr<ms_speaker_cal>(new (std::nothrow) ms_speaker_cal());
    if (!cal) return MS_ERR_OUT_OF_MEMORY;
    cal->signal = *s;
    cal->layout = layoutOf(*s);
    const float rate = s->sample_rate;
    cal->pre = static_cast<std::uint32_t>(std::lround(0.05 * rate));
    cal->segment = cal->pre + cal->layout.sweep + cal->layout.gap;
    cal->N = nextPow2(static_cast<std::uint64_t>(cal->segment) + cal->layout.sweep);
    cal->roomFrames = static_cast<std::uint32_t>(std::lround(std::min(0.5, s->gap_seconds - 0.1) * rate));
    cal->NF = std::max<std::uint32_t>(16384, nextPow2(cal->roomFrames));
    // GCC-PHAT reference: the lead and the first (left) sweep alone. The whole signal would repeat the same sweep, and the repeats would
    // make a second correlation peak as high as the first.
    std::vector<float> interleaved(static_cast<std::size_t>(cal->layout.frames) * s->channels);
    ms_speaker_cal_generate(s, interleaved.data(), cal->layout.frames);
    cal->reference.assign(cal->layout.lead + cal->layout.sweep, 0.0f);
    for (uint32_t n = 0; n < cal->reference.size(); ++n) cal->reference[n] = interleaved[static_cast<std::size_t>(n) * s->channels];
    mspatial::core::RealFft fft(cal->N);
    std::vector<float> time(cal->N);
    for (int kind = 0; kind < (s->channels == 3 ? 2 : 1); ++kind) {
        std::vector<float> sweep;
        makeSweep(*s, kind == 1, sweep);
        std::fill(time.begin(), time.end(), 0.0f);
        std::copy(sweep.begin(), sweep.end(), time.begin());
        cal->sweepRe[kind].resize(cal->N / 2);
        cal->sweepIm[kind].resize(cal->N / 2);
        fft.forward(time.data(), cal->sweepRe[kind].data(), cal->sweepIm[kind].data());
        double peak = 0.0;
        for (uint32_t k = 1; k < cal->N / 2; ++k)
            peak = std::max(peak, double(cal->sweepRe[kind][k]) * cal->sweepRe[kind][k] + double(cal->sweepIm[kind][k]) * cal->sweepIm[kind][k]);
        cal->sweepFloor[kind] = static_cast<float>(1e-5 * peak);  // the regularisation of the division, 50 dB under the sweep's peak
    }
    *out = cal.release();
    return MS_OK;
}

extern "C" void ms_speaker_cal_destroy(ms_speaker_cal* cal) { delete cal; }

extern "C" uint32_t ms_speaker_cal_recording_count(const ms_speaker_cal* cal) { return cal ? static_cast<uint32_t>(cal->takes.size()) : 0; }

extern "C" ms_status ms_speaker_cal_remove_last(ms_speaker_cal* cal) {
    if (!cal) return MS_ERR_INVALID_ARGUMENT;
    if (cal->takes.empty()) return MS_ERR_NOT_FOUND;
    cal->takes.pop_back();
    return MS_OK;
}

extern "C" ms_status ms_speaker_cal_add_recording(ms_speaker_cal* cal, const float* mono, uint32_t frames, ms_speaker_cal_take* info) {
    if (!cal || !mono) return MS_ERR_INVALID_ARGUMENT;
    if (cal->takes.size() >= MS_SPEAKER_CAL_MAX_POSITIONS) return MS_ERR_LIMIT_REACHED;
    const ms_speaker_cal_signal& s = cal->signal;
    const Layout& l = cal->layout;
    const double rate = s.sample_rate;
    if (frames < l.frames) return MS_ERR_INVALID_ARGUMENT;
    for (uint32_t n = 0; n < frames; ++n)
        if (!std::isfinite(mono[n])) return MS_ERR_INVALID_ARGUMENT;
    float latency = 0.0f, confidence = 0.0f;
    // Latencies up to what the recording has room for, and short of the next sweep.
    const double room = std::min({5.0, (frames - l.frames) / rate + 0.05, (l.sweep + l.gap) / rate - 0.05});
    const ms_status st = ms_latency_estimate(cal->reference.data(), static_cast<uint32_t>(cal->reference.size()), mono, frames, s.sample_rate,
                                             static_cast<float>(std::max(room, 0.01)), &latency, &confidence);
    if (st != MS_OK) return st;
    ms_speaker_cal::Take take;
    take.latency = latency;
    take.confidence = confidence;
    const auto anchor = static_cast<std::int64_t>(std::lround(latency * rate));

    // The noise floor, in the lead silence before anything arrives.
    double noise = 0.0;
    const std::int64_t quiet = std::min<std::int64_t>(frames, anchor + l.lead - static_cast<std::int64_t>(0.01 * rate));
    for (std::int64_t n = 0; n < quiet; ++n) noise += double(mono[n]) * mono[n];
    noise = quiet > 64 ? noise / static_cast<double>(quiet) : 0.0;

    mspatial::core::RealFft fft(cal->N), spectrum(cal->NF);
    std::vector<float> time(cal->N), re(cal->N / 2), im(cal->N / 2), ir(cal->N);
    std::vector<float> win(cal->NF), wre(cal->NF / 2), wim(cal->NF / 2);
    const double df = rate / cal->NF;
    for (uint32_t c = 0; c < s.channels; ++c) {
        const int kind = c == 2 ? 1 : 0;
        // The channel's segment: from pre before its sweep should arrive to the end of its gap.
        const std::int64_t begin = static_cast<std::int64_t>(l.start(c)) + anchor - cal->pre;
        std::fill(time.begin(), time.end(), 0.0f);
        double signalPower = 0.0;
        for (uint32_t n = 0; n < cal->segment; ++n) {
            const std::int64_t at = begin + n;
            if (at >= 0 && at < static_cast<std::int64_t>(frames)) time[n] = mono[at];
            if (n >= cal->pre && n < cal->pre + l.sweep) signalPower += double(time[n]) * time[n];
        }
        signalPower /= l.sweep;
        take.snr[c] = static_cast<float>(noise > 0.0 ? std::min(120.0, 10.0 * std::log10(std::max(signalPower, 1e-30) / noise)) : 120.0);
        // Regularised spectral division by the sweep: the impulse response, starting pre before the anchor.
        fft.forward(time.data(), re.data(), im.data());
        const std::vector<float>& xr = cal->sweepRe[kind];
        const std::vector<float>& xi = cal->sweepIm[kind];
        re[0] = im[0] = 0.0f;
        for (uint32_t k = 1; k < cal->N / 2; ++k) {
            const Complex y(re[k], im[k]), x(xr[k], xi[k]);
            const Complex h = y * std::conj(x) / (std::norm(x) + cal->sweepFloor[kind]);
            re[k] = static_cast<float>(h.real());
            im[k] = static_cast<float>(h.imag());
        }
        fft.inverse(re.data(), im.data(), ir.data());
        for (float& v : ir) v /= static_cast<float>(cal->N);
        // Arrival: the largest peak within 200 ms after the segment starts, refined by a parabola.
        const auto search = std::min<std::uint32_t>(cal->segment, cal->pre + static_cast<std::uint32_t>(0.2 * rate));
        std::uint32_t peak = 0;
        for (uint32_t n = 1; n < search; ++n)
            if (std::fabs(ir[n]) > std::fabs(ir[peak])) peak = n;
        double offset = 0.0;
        if (peak > 0 && peak + 1 < search) {
            const double a = std::fabs(ir[peak - 1]), b = std::fabs(ir[peak]), d = std::fabs(ir[peak + 1]), den = a - 2.0 * b + d;
            if (std::fabs(den) > 1e-30) offset = std::clamp(0.5 * (a - d) / den, -0.5, 0.5);
        }
        take.arrival[c] = static_cast<float>((static_cast<double>(anchor) - cal->pre + peak + offset) / rate);
        // The in-room window: from 10 ms before the peak, cosine-faded over its last quarter.
        const std::int64_t start = std::max<std::int64_t>(0, static_cast<std::int64_t>(peak) - static_cast<std::int64_t>(0.01 * rate));
        const std::uint32_t length = std::min<std::uint32_t>(cal->roomFrames, cal->segment - static_cast<std::uint32_t>(start));
        const std::uint32_t fade = length / 4;
        std::fill(win.begin(), win.end(), 0.0f);
        for (uint32_t n = 0; n < length; ++n) {
            double g = 1.0;
            if (n >= length - fade) g = 0.5 * (1.0 + std::cos(kPi * (n - (length - fade) + 1) / fade));
            win[n] = static_cast<float>(ir[start + n] * g);
        }
        spectrum.forward(win.data(), wre.data(), wim.data());
        auto& room = take.room[c];
        room.assign(cal->NF / 2 + 1, {0.0f, 0.0f});
        const double shift = static_cast<double>(start) - cal->pre;  // the window's start against the latency anchor, samples
        for (uint32_t k = 1; k < cal->NF / 2; ++k) {
            const Complex v = 0.5 * Complex(wre[k], wim[k]) * std::polar(1.0, -2.0 * kPi * k * shift / cal->NF);
            room[k] = {static_cast<float>(v.real()), static_cast<float>(v.imag())};
        }
        room[0] = {0.5f * wre[0], 0.0f};
        room[cal->NF / 2] = {0.5f * wim[0], 0.0f};
        // The direct sound: 1 ms before the peak to 4 ms after, the last 2 ms faded.
        const std::int64_t d0 = std::max<std::int64_t>(0, static_cast<std::int64_t>(peak) - static_cast<std::int64_t>(0.001 * rate));
        const auto dlen = static_cast<std::uint32_t>(0.005 * rate), dfade = static_cast<std::uint32_t>(0.002 * rate);
        std::fill(win.begin(), win.end(), 0.0f);
        for (uint32_t n = 0; n < dlen && d0 + n < static_cast<std::int64_t>(cal->segment); ++n) {
            double g = 1.0;
            if (n >= dlen - dfade) g = 0.5 * (1.0 + std::cos(kPi * (n - (dlen - dfade) + 1) / dfade));
            win[n] = static_cast<float>(ir[d0 + n] * g);
        }
        spectrum.forward(win.data(), wre.data(), wim.data());
        std::vector<double> power(cal->NF / 2 + 1, 0.0);
        for (uint32_t k = 1; k < cal->NF / 2; ++k) power[k] = 0.25 * (double(wre[k]) * wre[k] + double(wim[k]) * wim[k]);
        power[0] = power[1];
        power[cal->NF / 2] = power[cal->NF / 2 - 1];
        smoothToGrid(power, df, 1.0 / 3.0, take.directDb[c]);
    }
    if (info) {
        *info = ms_speaker_cal_take{};
        info->latency_s = take.latency;
        info->confidence = take.confidence;
        for (uint32_t c = 0; c < s.channels; ++c) {
            info->arrival_s[c] = take.arrival[c];
            info->snr_db[c] = take.snr[c];
        }
    }
    cal->takes.push_back(std::move(take));
    return MS_OK;
}

extern "C" void ms_speaker_cal_params_default(ms_speaker_cal_params* p) {
    if (!p) return;
    *p = ms_speaker_cal_params{};
    p->target = MS_SPEAKER_CAL_TARGET_FLAT;
    p->tilt_db_per_octave = 0.0f;
    p->smoothing_octaves = 1.0f / 6.0f;
    p->max_boost_db = 6.0f;
    p->modal_hz = 250.0f;
    p->modal_boost_db = 1.0f;
    p->max_cut_db = 12.0f;
    p->max_hz = 10000.0f;
    p->crossover_hz = 80.0f;
    p->max_filters = 16;
}

extern "C" ms_status ms_speaker_cal_analyse(const ms_speaker_cal* cal, const ms_speaker_cal_params* params, ms_speaker_cal_result* result) {
    if (!cal || !params || !result || !validParams(*params)) return MS_ERR_INVALID_ARGUMENT;
    const ms_speaker_cal_params& p = *params;
    const ms_speaker_cal_signal& s = cal->signal;
    const double rate = s.sample_rate, df = rate / cal->NF;
    const std::uint32_t channels = s.channels, bins = cal->NF / 2 + 1;
    const bool sub = channels == 3;
    const std::size_t T = cal->takes.size();
    if (T == 0) return MS_ERR_NOT_FOUND;
    ms_speaker_cal_result& r = *result;
    r = ms_speaker_cal_result{};
    r.channels = channels;
    r.recordings = static_cast<uint32_t>(T);
    for (std::uint32_t i = 0; i < G; ++i) r.grid_hz[i] = static_cast<float>(gridHz(i));
    const auto gridIndex = [](double hz) { return static_cast<std::uint32_t>(std::clamp(std::lround(12.0 * std::log2(hz / 20.0)), 0L, static_cast<long>(G - 1))); };

    // Each take's power per channel, and its 1/3-octave curve.
    std::vector<std::array<std::vector<double>, C>> power(T);
    for (std::size_t t = 0; t < T; ++t)
        for (std::uint32_t c = 0; c < channels; ++c) {
            power[t][c].resize(bins);
            for (std::uint32_t k = 0; k < bins; ++k) power[t][c][k] = std::norm(Complex(cal->takes[t].room[c][k]));
            if (t < MS_SPEAKER_CAL_MAX_POSITIONS) smoothToGrid(power[t][c], df, 1.0 / 3.0, r.position_db[t][c]);
        }

    // Takes left out: alignment unsure or too noisy; then, with three or more, one whose shape strays from the median of the others.
    std::vector<bool> kept(T, true);
    for (std::size_t t = 0; t < T; ++t) {
        float worst = 1e9f;
        for (std::uint32_t c = 0; c < channels; ++c) worst = std::min(worst, cal->takes[t].snr[c]);
        if (cal->takes[t].confidence < 1.5f || worst < 10.0f) kept[t] = false;  // reflections hold PHAT confidence near 2 to 4
    }
    const std::uint32_t lo100 = gridIndex(100.0), hi10k = gridIndex(std::min(10000.0, 0.45 * rate));
    std::vector<double> deviation(T, 0.0);
    {
        std::vector<std::size_t> live;
        for (std::size_t t = 0; t < T; ++t)
            if (kept[t]) live.push_back(t);
        if (live.size() >= 2) {
            for (std::uint32_t c = 0; c < 2; ++c) {
                std::array<double, G> med{};
                for (std::uint32_t i = 0; i < G; ++i) {
                    std::vector<double> v;
                    for (std::size_t t : live) v.push_back(r.position_db[t][c][i]);
                    med[i] = median(v);
                }
                for (std::size_t t : live) {
                    double mean = 0.0, sq = 0.0;
                    const double n = hi10k - lo100 + 1;
                    for (std::uint32_t i = lo100; i <= hi10k; ++i) mean += r.position_db[t][c][i] - med[i];
                    mean /= n;
                    for (std::uint32_t i = lo100; i <= hi10k; ++i) {
                        const double e = r.position_db[t][c][i] - med[i] - mean;
                        sq += e * e;
                    }
                    deviation[t] += 0.5 * std::sqrt(sq / n);
                }
            }
            if (live.size() >= 3) {
                std::vector<double> devs;
                for (std::size_t t : live) devs.push_back(deviation[t]);
                const double limit = std::max(2.0, 2.5 * median(devs));
                // At most a third of the takes go, worst first.
                std::vector<std::size_t> order = live;
                std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return deviation[a] > deviation[b]; });
                for (std::size_t j = 0; j < live.size() / 3; ++j)
                    if (deviation[order[j]] > limit) kept[order[j]] = false;
            }
        }
    }
    std::vector<std::size_t> use;
    for (std::size_t t = 0; t < T; ++t) {
        if (kept[t]) use.push_back(t);
        else if (t < 32) r.rejected_mask |= 1u << t;
    }
    if (use.empty()) return MS_ERR_NOT_FOUND;
    const double K = static_cast<double>(use.size());

    // Averages, arrivals, latency, SNR, consistency.
    std::array<std::vector<double>, C> average;
    for (std::uint32_t c = 0; c < channels; ++c) {
        average[c].assign(bins, 0.0);
        for (std::size_t t : use)
            for (std::uint32_t k = 0; k < bins; ++k) average[c][k] += power[t][c][k] / K;
        smoothToGrid(average[c], df, p.smoothing_octaves, r.measured_db[c]);
        for (std::uint32_t i = 0; i < G; ++i) {
            double lin = 0.0;
            for (std::size_t t : use) lin += std::pow(10.0, cal->takes[t].directDb[c][i] / 10.0) / K;
            r.direct_db[c][i] = static_cast<float>(toDb(lin));
        }
        std::vector<double> a, sn;
        for (std::size_t t : use) {
            a.push_back(cal->takes[t].arrival[c]);
            sn.push_back(cal->takes[t].snr[c]);
        }
        r.arrival_s[c] = static_cast<float>(median(a));
        r.snr_db = c == 0 ? static_cast<float>(median(sn)) : std::min(r.snr_db, static_cast<float>(median(sn)));
    }
    {
        std::vector<double> lat, dev;
        for (std::size_t t : use) {
            lat.push_back(cal->takes[t].latency);
            dev.push_back(deviation[t]);
        }
        r.latency_s = static_cast<float>(median(lat));
        r.consistency_db = use.size() >= 2 ? static_cast<float>(median(dev)) : 0.0f;
    }

    // The mains arrive together: the earlier one waits.
    const double delta[2] = {std::max(0.0, double(r.arrival_s[1]) - r.arrival_s[0]), std::max(0.0, double(r.arrival_s[0]) - r.arrival_s[1])};
    const auto H = [&](std::size_t t, std::uint32_t c, std::uint32_t k) { return Complex(cal->takes[t].room[c][k]); };
    const auto omega = [&](std::uint32_t k) { return 2.0 * kPi * k * df; };

    // What the correction is fitted to: each main as the engine plays it.
    std::array<std::vector<double>, 2> system;
    double gain = 1.0, relDelay = 0.0;
    int polarity = 1;
    if (!sub) {
        system[0] = average[0];
        system[1] = average[1];
    } else {
        const double xo = p.crossover_hz;
        // The subwoofer's level: its feed is the sum of both channels below the crossover, so a mono signal gives it twice, against the
        // target at the mains' mono level. A median over its band, so a room mode does not set it.
        std::vector<double> mono(bins, 0.0), subPower(bins, 0.0);
        for (std::size_t t : use)
            for (std::uint32_t k = 1; k < bins; ++k) {
                const Complex m = H(t, 0, k) * std::polar(1.0, -omega(k) * delta[0]) + H(t, 1, k) * std::polar(1.0, -omega(k) * delta[1]);
                mono[k] += std::norm(m) / K;
                subPower[k] += 4.0 * std::norm(H(t, 2, k)) / K;
            }
        float monoDb[G], subDb[G];
        smoothToGrid(mono, df, 1.0 / 3.0, monoDb);
        smoothToGrid(subPower, df, 1.0 / 3.0, subDb);
        double offset = 0.0;
        int n = 0;
        for (std::uint32_t i = gridIndex(500.0); i <= gridIndex(2000.0); ++i, ++n) offset += monoDb[i] - targetShape(p, gridHz(i));
        offset /= n;
        std::vector<double> diff;
        for (std::uint32_t i = gridIndex(std::max(25.0, xo / 3.0)); i <= gridIndex(xo / 1.4); ++i)
            diff.push_back(offset + targetShape(p, gridHz(i)) - subDb[i]);
        const double gainDb = std::clamp(median(diff), -24.0, 12.0);
        gain = std::pow(10.0, gainDb / 20.0);
        r.trim_db[2] = static_cast<float>(gainDb);

        // Polarity and delay: the summed response from xo/2 to 2xo closest to an in-phase sum, judged per octave.
        const auto k0 = static_cast<std::uint32_t>(std::ceil(xo / 2.0 / df)), k1 = std::min(bins - 1, static_cast<std::uint32_t>(xo * 2.0 / df));
        std::vector<std::vector<Complex>> A(use.size()), B(use.size());
        std::vector<double> bound(k1 + 1, 0.0), w(k1 + 1, 0.0);
        for (std::size_t j = 0; j < use.size(); ++j) {
            A[j].resize(k1 + 1);
            B[j].resize(k1 + 1);
            for (std::uint32_t k = k0; k <= k1; ++k) {
                const double hz = k * df;
                A[j][k] = lr4High(hz, xo) * (H(use[j], 0, k) * std::polar(1.0, -omega(k) * delta[0]) + H(use[j], 1, k) * std::polar(1.0, -omega(k) * delta[1]));
                B[j][k] = 2.0 * gain * lr4Low(hz, xo) * H(use[j], 2, k);
                bound[k] += std::pow(std::abs(A[j][k]) + std::abs(B[j][k]), 2.0) / K;
                w[k] = 1.0 / hz;
            }
        }
        const auto loss = [&](int pol, double d) {
            double sum = 0.0, wsum = 0.0;
            for (std::uint32_t k = k0; k <= k1; ++k) {
                double pw = 0.0;
                const Complex turn = static_cast<double>(pol) * std::polar(1.0, -omega(k) * d);
                for (std::size_t j = 0; j < use.size(); ++j) pw += std::norm(A[j][k] + B[j][k] * turn) / K;
                sum += w[k] * 10.0 * std::log10(std::max(bound[k], 1e-30) / std::max(pw, 1e-30));
                wsum += w[k];
            }
            return wsum > 0.0 ? sum / wsum : 0.0;
        };
        r.crossover_loss_before_db = static_cast<float>(loss(1, 0.0));
        double best = 1e30;
        for (int pol : {1, -1})
            for (int step = -200; step <= 200; ++step) {
                const double d = step * 1e-4;
                const double c = loss(pol, d) + 1e-4 * std::fabs(step);  // ties go to the smaller delay
                if (c < best) { best = c; polarity = pol; relDelay = d; }
            }
        r.crossover_loss_db = static_cast<float>(loss(polarity, relDelay));
        r.sub_inverted = polarity < 0 ? 1u : 0u;
        r.sub_relative_delay_s = static_cast<float>(relDelay);
        for (int m = 0; m < 2; ++m) {
            system[m].assign(bins, 0.0);
            for (std::size_t t : use)
                for (std::uint32_t k = 1; k < bins; ++k) {
                    const double hz = k * df;
                    const Complex v = lr4High(hz, xo) * H(t, m, k) * std::polar(1.0, -omega(k) * delta[m]) +
                                      gain * polarity * lr4Low(hz, xo) * H(t, 2, k) * std::polar(1.0, -omega(k) * relDelay);
                    system[m][k] += std::norm(v) / K;
                }
            system[m][0] = system[m][1];
        }
    }

    // Delays to apply: the mains' alignment, and the subwoofer's delay against them (whichever side has to wait).
    r.delay_s[0] = static_cast<float>(delta[0] + std::max(0.0, -relDelay));
    r.delay_s[1] = static_cast<float>(delta[1] + std::max(0.0, -relDelay));
    if (sub) r.delay_s[2] = static_cast<float>(std::max(0.0, relDelay));

    // Targets and the problem for each main.
    Problem problem[2];
    double level[2]{};
    for (int m = 0; m < 2; ++m) {
        float fine[G], wide[G];
        smoothToGrid(system[m], df, p.smoothing_octaves, fine);
        smoothToGrid(system[m], df, 1.0 / 3.0, wide);
        double offset = 0.0;
        int n = 0;
        for (std::uint32_t i = gridIndex(500.0); i <= gridIndex(2000.0); ++i, ++n) offset += fine[i] - targetShape(p, gridHz(i));
        offset /= n;
        level[m] = offset;
        std::array<double, G> target{};
        for (std::uint32_t i = 0; i < G; ++i) {
            target[i] = offset + targetShape(p, gridHz(i));
            r.system_db[m][i] = fine[i];
            r.target_db[m][i] = static_cast<float>(target[i]);
        }
        // The low end the speakers (or the subwoofer) really play: down from 300 Hz while within 8 dB of the target.
        std::uint32_t low = gridIndex(300.0);
        while (low > 0 && wide[low - 1] >= target[low - 1] - 8.0) --low;
        const double fLow = gridHz(low);
        Problem& q = problem[m];
        q.hardBoost = p.max_boost_db;
        q.minHz = fLow;
        q.maxHz = std::min<double>(p.max_hz, 0.45 * rate);
        for (std::uint32_t i = 0; i < G; ++i) {
            const double hz = gridHz(i);
            const bool inBand = hz >= fLow && hz <= q.maxHz;
            double upper = hz < p.modal_hz ? p.modal_boost_db : p.max_boost_db;
            if (hz < 1.4 * fLow) upper = 0.0;  // never boost into the roll-off
            double lower = -p.max_cut_db;
            if (!inBand) {
                upper = std::min(upper, 0.5);
                if (hz > q.maxHz) lower = -1.0;
            }
            q.upper[i] = upper;
            q.lower[i] = lower;
            q.weight[i] = inBand ? 1.0 : 0.25;
            double want = target[i] - fine[i];
            if (want > 0.0) want = std::min(want, std::max(0.0, target[i] - wide[i]));  // a narrow dip is not filled
            q.desired[i] = inBand ? std::clamp(want, lower, upper) : 0.0;
        }
    }

    // The problem both speakers share: the single-EQ answer, and with 2.1 the bass both channels feed the subwoofer with.
    Problem shared;
    shared.hardBoost = p.max_boost_db;
    shared.minHz = std::max(problem[0].minHz, problem[1].minHz);
    shared.maxHz = problem[0].maxHz;
    for (std::uint32_t i = 0; i < G; ++i) {
        shared.upper[i] = std::min(problem[0].upper[i], problem[1].upper[i]);
        shared.lower[i] = std::max(problem[0].lower[i], problem[1].lower[i]);
        shared.weight[i] = std::min(problem[0].weight[i], problem[1].weight[i]);
        shared.desired[i] = std::clamp(0.5 * (problem[0].desired[i] + problem[1].desired[i]), shared.lower[i], shared.upper[i]);
    }
    // 2.1: up to four filters below twice the crossover are common to both channels, so the subwoofer, fed by their sum, gets one
    // correction; everything else is each speaker's own.
    std::vector<ms_eq_filter> base;
    std::array<double, G> baseResponse{};
    if (sub) {
        Problem low = shared;
        low.maxHz = 1.5 * p.crossover_hz;
        for (std::uint32_t i = 0; i < G; ++i)
            if (gridHz(i) > 2.0 * p.crossover_hz) low.weight[i] = 0.0;
        PeakFitter common(low, rate, baseResponse);
        common.fit(std::min<std::uint32_t>(4, p.max_filters / 2));
        common.enforceCap({});
        base = common.filters();
        baseResponse = common.sum();
    }
    const auto own = static_cast<std::uint32_t>(p.max_filters - base.size());
    double headroom = 0.0;
    std::vector<ms_eq_filter> chosen[2];
    for (int m = 0; m < 2; ++m) {
        PeakFitter mine(problem[m], rate, baseResponse);
        mine.fit(own);
        mine.enforceCap(base);
        chosen[m] = base;
        chosen[m].insert(chosen[m].end(), mine.filters().begin(), mine.filters().end());
        for (std::uint32_t i = 0; i < G; ++i) {
            double db = 0.0;
            for (const auto& f : chosen[m]) db += filterDb(f, gridHz(i), rate);
            r.correction_db[m][i] = static_cast<float>(db);
            headroom = std::max(headroom, db);
        }
    }
    PeakFitter both(shared, rate, baseResponse);
    both.fit(own);
    both.enforceCap(base);
    std::vector<ms_eq_filter> sharedFilters = base;
    sharedFilters.insert(sharedFilters.end(), both.filters().begin(), both.filters().end());
    // Trims: the louder main comes down to the quieter; the subwoofer follows the mains' mean trim.
    const double quiet = std::min(level[0], level[1]);
    for (int m = 0; m < 2; ++m) r.trim_db[m] = static_cast<float>(quiet - level[m]);
    if (sub) r.trim_db[2] = static_cast<float>(std::clamp(r.trim_db[2] + 0.5 * (r.trim_db[0] + r.trim_db[1]), -24.0, 12.0));
    for (int m = 0; m < 2; ++m) {
        ms_output_eq& eq = r.eq[m];
        eq.count = static_cast<uint32_t>(chosen[m].size());
        std::copy(chosen[m].begin(), chosen[m].end(), eq.filters);
        eq.preamp_db = static_cast<float>(r.trim_db[m] - headroom);
        for (std::uint32_t i = 0; i < G; ++i) r.corrected_db[m][i] = r.system_db[m][i] + r.correction_db[m][i] + r.trim_db[m];
    }
    r.shared_eq.count = static_cast<uint32_t>(sharedFilters.size());
    std::copy(sharedFilters.begin(), sharedFilters.end(), r.shared_eq.filters);
    double sharedPeak = 0.0;
    const auto sharedResponse = both.sum();
    for (std::uint32_t i = 0; i < G; ++i) sharedPeak = std::max(sharedPeak, sharedResponse[i]);
    r.shared_eq.preamp_db = static_cast<float>(0.5 * (r.trim_db[0] + r.trim_db[1]) - sharedPeak);

    // Quality: SNR, agreement between positions, and how many takes were kept.
    const double qSnr = std::clamp((r.snr_db - 15.0) / 25.0, 0.0, 1.0);
    const double qConsistency = std::clamp(1.0 - (r.consistency_db - 1.0) / 4.0, 0.0, 1.0);
    const double qCount = std::min(1.0, K / 3.0) * std::sqrt(K / static_cast<double>(T));
    r.quality = static_cast<float>(qSnr * qConsistency * qCount);
    return MS_OK;
}

extern "C" ms_status ms_speaker_cal_plant(const ms_speaker_cal_result* r, uint32_t eqApplied, uint32_t delaysApplied, ms_speaker_plant* plant) {
    if (!r || !plant || (r->channels != 2 && r->channels != 3)) return MS_ERR_INVALID_ARGUMENT;
    *plant = ms_speaker_plant{};
    double mean = 0.0;
    int n = 0;
    float db[2][G];
    for (int m = 0; m < 2; ++m)
        for (std::uint32_t i = 0; i < G; ++i) {
            // What the canceller's speaker path adds beyond the target shape.
            db[m][i] = (eqApplied ? r->corrected_db[m][i] - r->trim_db[m] : r->system_db[m][i]) - r->target_db[m][i];
            if (r->grid_hz[i] >= 200.0f && r->grid_hz[i] <= 7000.0f) { mean += db[m][i]; ++n; }
        }
    mean = n ? mean / n : 0.0;
    for (int m = 0; m < 2; ++m)
        for (std::uint32_t i = 0; i < G; ++i) plant->magnitude_db[m][i] = static_cast<float>(std::clamp(db[m][i] - mean, -6.0, 6.0));
    if (!delaysApplied) {
        const double centre = 0.5 * (double(r->arrival_s[0]) + r->arrival_s[1]);
        for (int m = 0; m < 2; ++m) plant->delay_s[m] = static_cast<float>(std::clamp(r->arrival_s[m] - centre, -0.01, 0.01));
    }
    return MS_OK;
}

extern "C" ms_status ms_speaker_correction_from_cal(const ms_speaker_cal_result* r, ms_speaker_correction* out) {
    if (!r || !out || (r->channels != 2 && r->channels != 3)) return MS_ERR_INVALID_ARGUMENT;
    *out = ms_speaker_correction{};
    double headroom = 0.0;
    for (int m = 0; m < 2; ++m) {
        ms_speaker_channel_correction& ch = out->channel[m];
        ch.count = std::min<uint32_t>(r->eq[m].count, MS_SPEAKER_CORRECTION_MAX_FILTERS);
        std::copy(r->eq[m].filters, r->eq[m].filters + ch.count, ch.filters);
        ch.trim_db = r->eq[m].preamp_db;
        ch.delay_s = r->delay_s[m];
        headroom = std::max(headroom, double(r->trim_db[m]) - r->eq[m].preamp_db);
    }
    if (r->channels == 3) {
        // The subwoofer's feed carries the mains' boosts, so it gives up the same headroom.
        out->channel[2].trim_db = static_cast<float>(std::clamp(r->trim_db[2] - headroom, -24.0, 24.0));
        out->channel[2].delay_s = r->delay_s[2];
        out->channel[2].invert = r->sub_inverted;
    }
    return MS_OK;
}

extern "C" ms_status ms_engine_set_speaker_correction(ms_engine* engine, const ms_speaker_correction* in) {
    if (!engine) return MS_ERR_INVALID_ARGUMENT;
    ms_engine& e = *engine;
    if (in && e.target.load() == MS_PROFILE_HEADPHONES) return MS_ERR_UNSUPPORTED;
    if (e.fixedLayout) return in ? MS_ERR_UNSUPPORTED : MS_OK;
    using namespace mspatial::core;
    SpeakerCorrectionDesign d{};
    if (in) {
        for (std::uint32_t c = 0; c < C; ++c) {
            const ms_speaker_channel_correction& ch = in->channel[c];
            const double delay = double(ch.delay_s) * e.rate;
            if (!(std::fabs(ch.trim_db) <= 24.0f) || !(ch.delay_s >= 0.0f && ch.delay_s <= 0.02f) || !(delay < SpeakerCorrectionStage::kRing - 16))
                return MS_ERR_INVALID_ARGUMENT;
            const std::uint32_t count = c < 2 ? ch.count : 0;
            if (count > MS_SPEAKER_CORRECTION_MAX_FILTERS) return MS_ERR_INVALID_ARGUMENT;
            for (std::uint32_t i = 0; i < count; ++i) {
                const ms_eq_filter& f = ch.filters[i];
                if (!(f.hz >= 20.0f && f.hz <= 0.45f * e.rate) || !(std::fabs(f.gain_db) <= 24.0f) || !(f.q >= 0.1f && f.q <= 20.0f)) return MS_ERR_INVALID_ARGUMENT;
                Biquad& b = d.channel[c].stages[i];
                switch (f.type) {
                    case MS_EQ_PEAK: b = designPeak(f.hz, f.q, f.gain_db, e.rate); break;
                    case MS_EQ_LOW_SHELF: b = designLowShelf(f.hz, f.gain_db, e.rate); break;
                    case MS_EQ_HIGH_SHELF: b = designHighShelf(f.hz, f.gain_db, e.rate); break;
                    case MS_EQ_LOW_PASS: b = designLowpass(f.hz, f.q, e.rate); break;
                    case MS_EQ_HIGH_PASS: b = designHighpass(f.hz, f.q, e.rate); break;
                    default: return MS_ERR_INVALID_ARGUMENT;
                }
            }
            d.channel[c].count = count;
            d.channel[c].gain = std::pow(10.0f, ch.trim_db / 20.0f) * (ch.invert ? -1.0f : 1.0f);
            d.channel[c].delay = static_cast<float>(delay);
        }
        d.on = true;
    }
    e.speakerCorrection.set(d);
    return MS_OK;
}
