// Equal-loudness compensation tests. Everything renders to memory; nothing here touches a device.
#include "marathon_spatial/marathon_spatial_loudness.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
constexpr double kRate = 48000.0, kTwoPi = 6.283185307179586;
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
void within(double actual, double lo, double hi, const char* what) {
    const bool ok = actual >= lo && actual <= hi;
    std::printf("%s %-62s %.5g in [%.5g, %.5g]\n", ok ? "  ok" : "FAIL", what, actual, lo, hi);
    if (!ok) ++failures;
}
ms_loudness_comp_params at(float listening, float reference = 83.0f) {
    ms_loudness_comp_params p;
    ms_loudness_comp_params_default(&p);
    p.listening_phon = listening;
    p.reference_phon = reference;
    return p;
}
ms_loudness_comp* make(std::uint32_t channels) {
    ms_loudness_comp_desc d{float(kRate), channels};
    ms_loudness_comp* c = nullptr;
    ms_loudness_comp_create(&d, &c);
    return c;
}
std::vector<float> noise(std::size_t frames, unsigned seed) {
    std::vector<float> x(frames);
    unsigned s = seed;
    for (float& v : x) { s = s * 1664525u + 1013904223u; v = float((s >> 8) / double(1u << 24) - 0.5) * 0.5f; }
    return x;
}
// Amplitude at hz over the second half, Hann windowed.
double component(const std::vector<float>& x, double hz) {
    const std::size_t from = x.size() / 2, count = x.size() - from;
    double re = 0, im = 0, norm = 0;
    for (std::size_t n = from; n < x.size(); ++n) {
        const double w = 0.5 - 0.5 * std::cos(kTwoPi * (n - from) / double(count));
        re += w * x[n] * std::cos(kTwoPi * hz * n / kRate);
        im += w * x[n] * std::sin(kTwoPi * hz * n / kRate);
        norm += w;
    }
    return 2 * std::sqrt(re * re + im * im) / norm;
}
}  // namespace

int main() {
    std::printf("ISO 226:2023 contours\n");
    {
        double worst = 0;
        for (float phon : {20.0f, 40.0f, 60.0f, 83.0f, 90.0f}) worst = std::max(worst, double(std::fabs(ms_iso226_spl(phon, 1000.0f) - phon)));
        within(worst, 0, 1e-4, "1 kHz: dB SPL equals the phon value (20 to 90 phon)");
        // Values from formula (1) and Table 1 of ISO 226:2023, worked by hand. The often-quoted "62 dB at 100 Hz, 40 phon"
        // is not what the standard's formula gives: it gives 64.2 dB (ISO 226:2003 gave 64.4 dB).
        within(ms_iso226_spl(40, 100), 63.7, 64.7, "40 phon at 100 Hz (64.2 dB SPL)");
        within(ms_iso226_spl(40, 20), 99.2, 100.2, "40 phon at 20 Hz (99.7 dB SPL)");
        within(ms_iso226_spl(40, 4000), 36.2, 37.2, "40 phon at 4 kHz (36.7 dB SPL)");
        within(ms_iso226_spl(40, 10000), 53.9, 54.9, "40 phon at 10 kHz (54.4 dB SPL)");
        // Bass contours bunch together at high levels: 20 Hz needs fewer extra dB than 1 kHz for the same loudness step.
        within(ms_iso226_spl(80, 20) - ms_iso226_spl(40, 20), 15, 30, "20 Hz: 40 to 80 phon takes far less than 40 dB");
        bool monotonic = true;
        for (float hz : {20.0f, 63.0f, 250.0f, 1000.0f, 4000.0f, 12500.0f})
            for (float phon = 20; phon < 90; phon += 5) monotonic = monotonic && ms_iso226_spl(phon + 5, hz) > ms_iso226_spl(phon, hz);
        check(monotonic, "every contour lies above the quieter one");
    }

    std::printf("target response\n");
    {
        double worst = 0;
        const ms_loudness_comp_params same = at(83);
        for (float hz = 20; hz < 20000; hz *= 1.1f) worst = std::max(worst, double(std::fabs(ms_loudness_comp_response(&same, hz))));
        within(worst, 0, 0, "listening at the reference: 0 dB everywhere");
        ms_loudness_comp_params off = at(40);
        off.enabled = 0;
        check(ms_loudness_comp_response(&off, 60) == 0.0f, "disabled: 0 dB");
        for (float phon : {40.0f, 60.0f}) {
            const ms_loudness_comp_params p = at(phon);
            within(std::fabs(ms_loudness_comp_response(&p, 1000)), 0, 1e-4, "0 dB at 1 kHz");
        }
        const ms_loudness_comp_params p70 = at(70), p60 = at(60), p50 = at(50), p40 = at(40);
        const double b70 = ms_loudness_comp_response(&p70, 100), b60 = ms_loudness_comp_response(&p60, 100);
        const double b50 = ms_loudness_comp_response(&p50, 100), b40 = ms_loudness_comp_response(&p40, 100);
        std::printf("     100 Hz boost at 70/60/50/40 phon: %.2f %.2f %.2f %.2f dB\n", b70, b60, b50, b40);
        check(b70 > 0 && b60 > b70 && b50 > b60 && b40 > b50, "bass boost grows as the level drops");
        within(ms_loudness_comp_response(&p40, 30), 12, 12, "clamped at max_boost_db (12)");
        ms_loudness_comp_params half = p60;
        half.amount = 0.5f;
        within(ms_loudness_comp_response(&half, 100) / b60, 0.499, 0.501, "amount scales the correction");
        const ms_loudness_comp_params loud = at(90);
        check(ms_loudness_comp_response(&loud, 100) < 0, "louder than the reference: bass is cut");
        within(ms_loudness_comp_phon_for_volume(83, -30), 53, 53, "volume -30 dB from 83 phon is 53 phon");
        within(ms_loudness_comp_phon_for_volume(83, -90), 20, 20, "volume is clamped to the standard's 20 phon");
    }

    std::printf("fitted bank against the target, 40 Hz to 12 kHz\n");
    {
        std::vector<float> hz, db;
        for (double f = 40; f <= 12000.0001; f *= std::pow(2.0, 1.0 / 24)) hz.push_back(float(f));
        db.resize(hz.size());
        for (float rate : {44100.0f, 48000.0f, 96000.0f})
            for (float phon : {40.0f, 50.0f, 60.0f, 70.0f, 80.0f}) {
                const ms_loudness_comp_params p = at(phon);
                ms_loudness_comp_filter_response(&p, rate, hz.data(), db.data(), uint32_t(hz.size()));
                double worst = 0;
                for (std::size_t n = 0; n < hz.size(); ++n) worst = std::max(worst, double(std::fabs(db[n] - ms_loudness_comp_response(&p, hz[n]))));
                char what[96];
                std::snprintf(what, sizeof what, "%2.0f phon at %5.0f Hz: largest error (dB)", phon, rate);
                within(worst, 0, 1.0, what);
            }
        ms_loudness_comp_params half = at(45);
        half.amount = 0.6f;
        half.max_boost_db = 18.0f;
        ms_loudness_comp_filter_response(&half, 48000, hz.data(), db.data(), uint32_t(hz.size()));
        double worst = 0;
        for (std::size_t n = 0; n < hz.size(); ++n) worst = std::max(worst, double(std::fabs(db[n] - ms_loudness_comp_response(&half, hz[n]))));
        within(worst, 0, 1.0, "45 phon, amount 0.6, max 18 dB: largest error (dB)");
    }

    std::printf("processing\n");
    {
        // Passthrough: fresh object, disabled, listening at the reference.
        const std::vector<float> in = noise(9000, 7);
        ms_loudness_comp* c = make(2);
        std::vector<float> l = in, r = noise(9000, 9), rIn = r;
        float* io[2] = {l.data(), r.data()};
        ms_loudness_comp_process(c, io, uint32_t(l.size()));
        check(std::memcmp(l.data(), in.data(), in.size() * 4) == 0 && std::memcmp(r.data(), rIn.data(), r.size() * 4) == 0,
              "fresh object: bit-identical");
        ms_loudness_comp_params off = at(40);
        off.enabled = 0;
        ms_loudness_comp_set_params(c, &off);
        l = in;
        ms_loudness_comp_process(c, io, uint32_t(l.size()));
        check(std::memcmp(l.data(), in.data(), in.size() * 4) == 0, "disabled: bit-identical");
        // Engage, then return to the reference: after the glide the output is the input again, bit for bit.
        const ms_loudness_comp_params quiet = at(45), same = at(83);
        ms_loudness_comp_set_params(c, &quiet);
        for (int b = 0; b < 20; ++b) { l = in; r = rIn; ms_loudness_comp_process(c, io, 512); }
        check(std::memcmp(l.data(), in.data(), 512 * 4) != 0, "engaged: the signal changes");
        ms_loudness_comp_set_params(c, &same);
        for (int b = 0; b < 200; ++b) { l = in; r = rIn; ms_loudness_comp_process(c, io, 512); }
        l = in; r = rIn;
        ms_loudness_comp_process(c, io, uint32_t(l.size()));
        check(std::memcmp(l.data(), in.data(), in.size() * 4) == 0, "back at the reference after the glide: bit-identical");
        ms_loudness_comp_destroy(c);
    }
    {
        // Tones through the settled filter match the fitted response.
        ms_loudness_comp* c = make(1);
        const ms_loudness_comp_params p = at(50);
        ms_loudness_comp_set_params(c, &p);
        ms_loudness_comp_reset(c);
        double worst = 0;
        for (float hz : {60.0f, 200.0f, 1000.0f, 3000.0f, 10000.0f}) {
            std::vector<float> x(48000);
            for (std::size_t n = 0; n < x.size(); ++n) x[n] = float(0.1 * std::sin(kTwoPi * hz * n / kRate));
            float* io[1] = {x.data()};
            ms_loudness_comp_process(c, io, uint32_t(x.size()));
            float want;
            ms_loudness_comp_filter_response(&p, float(kRate), &hz, &want, 1);
            worst = std::max(worst, std::fabs(20 * std::log10(component(x, hz) / 0.1) - want));
            ms_loudness_comp_reset(c);
        }
        within(worst, 0, 0.05, "tone gains match the fitted response (dB)");
        ms_loudness_comp_destroy(c);
    }
    {
        // Volume sweep from 83 to 30 phon and back over 4 s on a 1 kHz tone (where the target is 0 dB) plus a 100 Hz tone:
        // the output's fourth difference (a steep high-pass) must stay near that of the steady tones, no NaN. A step of d in
        // the output adds up to 6 d to it, so a zipper step of a few 1e-5 would show.
        ms_loudness_comp* c = make(1);
        const std::size_t frames = std::size_t(kRate * 4);
        std::vector<float> x(frames);
        for (std::size_t n = 0; n < frames; ++n)
            x[n] = float(0.2 * std::sin(kTwoPi * 1000 * n / kRate) + 0.05 * std::sin(kTwoPi * 100 * n / kRate));
        const std::uint32_t block = 256;
        bool finite = true;
        double worstJump = 0, peak = 0;
        double h[4] = {0, 0, 0, 0};
        for (std::size_t start = 0; start < frames; start += block) {
            const double t = double(start) / frames;
            const double phon = 83.0 - 53.0 * (t < 0.5 ? 2 * t : 2 - 2 * t);
            const ms_loudness_comp_params p = at(float(phon));
            ms_loudness_comp_set_params(c, &p);
            float* io[1] = {x.data() + start};
            ms_loudness_comp_process(c, io, block);
            for (std::size_t n = start; n < start + block; ++n) {
                finite = finite && std::isfinite(x[n]);
                peak = std::max(peak, double(std::fabs(x[n])));
                if (n >= 4) worstJump = std::max(worstJump, std::fabs(x[n] - 4 * h[3] + 6 * h[2] - 4 * h[1] + h[0]));
                h[0] = h[1]; h[1] = h[2]; h[2] = h[3]; h[3] = x[n];
            }
        }
        check(finite, "volume sweep: no NaN or infinity");
        // Fourth difference of the steady 1 kHz tone: 0.2 (2 pi 1000/48000)^4 = 5.9e-5; the 100 Hz part adds almost nothing,
        // and float rounding about 1e-7 per sample times 16.
        within(worstJump, 0, 1e-4, "volume sweep: largest fourth difference");
        within(peak, 0.2, 0.5, "volume sweep: peak level");
        ms_loudness_comp_destroy(c);
    }
    {
        // Odd inputs.
        ms_loudness_comp_params p = at(NAN);
        p.amount = INFINITY;
        p.max_boost_db = -5;
        check(std::isfinite(ms_loudness_comp_response(&p, 50)), "non-finite parameters are sanitised");
        ms_loudness_comp* c = nullptr;
        ms_loudness_comp_desc bad{48000, 0};
        check(ms_loudness_comp_create(&bad, &c) == MS_ERR_INVALID_ARGUMENT && !c, "zero channels refused");
        bad = {1000, 2};
        check(ms_loudness_comp_create(&bad, &c) == MS_ERR_INVALID_ARGUMENT, "1 kHz sample rate refused");
        c = make(MS_LOUDNESS_COMP_MAX_CHANNELS);
        const ms_loudness_comp_params q = at(20);
        ms_loudness_comp_set_params(c, &q);
        std::vector<std::vector<float>> chans(MS_LOUDNESS_COMP_MAX_CHANNELS, std::vector<float>(4096, 0.0f));
        std::vector<float*> io;
        for (auto& ch : chans) { ch[0] = 1.0f; io.push_back(ch.data()); }   // an impulse
        bool finite = true;
        for (int b = 0; b < 40; ++b) {
            ms_loudness_comp_process(c, io.data(), 4096);
            for (auto& ch : chans) for (float v : ch) finite = finite && std::isfinite(v);
            for (auto& ch : chans) std::fill(ch.begin(), ch.end(), 0.0f);
        }
        check(finite, "32 channels, 20 phon, impulse then silence: finite");
        ms_loudness_comp_destroy(c);
    }

    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
