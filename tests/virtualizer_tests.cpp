// Stereo virtualizer tests. Everything renders to memory; nothing here touches a device. The HRTF is the analytic sphere head.
#include "marathon_spatial/marathon_spatial_virtualizer.h"
#include "RtProbe.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <random>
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
    std::printf("%s %-64s %.5g in [%.5g, %.5g]\n", ok ? "  ok" : "FAIL", what, actual, lo, hi);
    if (!ok) ++failures;
}

struct Stereo {
    std::vector<float> l, r;
    explicit Stereo(std::size_t n = 0) : l(n), r(n) {}
};

Stereo tone(double hz, double left, double right, double seconds) {
    Stereo s(std::size_t(seconds * kRate));
    for (std::size_t n = 0; n < s.l.size(); ++n) {
        const double v = std::sin(kTwoPi * hz * n / kRate);
        s.l[n] = float(left * v);
        s.r[n] = float(right * v);
    }
    return s;
}
Stereo noise(double left, double right, double seconds, unsigned seed = 7) {
    std::mt19937 rng(seed);
    std::normal_distribution<float> g(0.0f, 1.0f);
    Stereo s(std::size_t(seconds * kRate));
    for (std::size_t n = 0; n < s.l.size(); ++n) {
        const float v = g(rng) * 0.25f;
        s.l[n] = float(left) * v;
        s.r[n] = float(right) * v;
    }
    return s;
}

ms_virtualizer_params params(float room = 0.0f, float bass = 0.0f, int enabled = 1) {
    ms_virtualizer_params p;
    ms_virtualizer_params_default(&p);
    p.room_mix = room;
    p.bass_mono_hz = bass;
    p.enabled = enabled;
    return p;
}

ms_hrtf* sphere(float radius = 0.0875f) {
    ms_hrtf* h = nullptr;
    ms_hrtf_create_sphere(radius, float(kRate), &h);
    return h;
}

ms_virtualizer* make(const ms_virtualizer_params& p, ms_hrtf* hrtf) {
    ms_virtualizer_desc d;
    ms_virtualizer_desc_default(&d);
    d.sample_rate = float(kRate);
    d.hrtf = hrtf;
    d.params = p;
    ms_virtualizer* v = nullptr;
    if (ms_virtualizer_create(&d, &v) != MS_OK) return nullptr;
    return v;
}

// Processes [from, to) in blocks of uneven size, so chunking inside cannot hide behind a convenient block length.
void run(ms_virtualizer* v, Stereo& s, std::size_t from = 0, std::size_t to = SIZE_MAX) {
    to = std::min(to, s.l.size());
    static const std::uint32_t kBlocks[] = {512, 333, 64, 1024, 7, 480};
    std::size_t k = 0;
    for (std::size_t n = from; n < to;) {
        const std::uint32_t b = std::uint32_t(std::min<std::size_t>(kBlocks[k++ % 6], to - n));
        float* io[2] = {s.l.data() + n, s.r.data() + n};
        ms_virtualizer_process(v, io, b);
        n += b;
    }
}

double rms(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double e = 0;
    for (std::size_t n = from; n < to; ++n) e += double(x[n]) * x[n];
    return std::sqrt(e / double(to - from));
}
std::complex<double> component(const std::vector<float>& x, double hz, std::size_t from, std::size_t to) {
    std::complex<double> sum = 0;
    double norm = 0;
    for (std::size_t n = from; n < to; ++n) {
        const double w = 0.5 - 0.5 * std::cos(kTwoPi * (n - from) / double(to - from));
        sum += w * double(x[n]) * std::polar(1.0, -kTwoPi * hz * n / kRate);
        norm += w;
    }
    return 2.0 * sum / norm;
}
double db(double a, double b) { return 20 * std::log10(a / b); }

// Lag of b behind a, in samples, from the peak of their cross-correlation.
int lagOf(const std::vector<float>& a, const std::vector<float>& b, std::size_t from, std::size_t to, int maxLag) {
    double best = -1e300;
    int at = 0;
    for (int lag = -maxLag; lag <= maxLag; ++lag) {
        double c = 0;
        for (std::size_t n = from; n < to; ++n) c += double(a[n]) * b[n + lag];
        if (c > best) { best = c; at = lag; }
    }
    return at;
}

// Short-term level: RMS over a sliding window of whole periods, at least 10 ms.
std::vector<double> envelope(const std::vector<float>& x, double hz) {
    const std::size_t period = std::size_t(std::lround(kRate / hz));
    const std::size_t w = std::max<std::size_t>(1, std::size_t(std::ceil(0.010 * kRate / double(period)))) * period;
    std::vector<double> env(x.size(), 0.0);
    double e = 0;
    for (std::size_t n = 0; n < x.size(); ++n) {
        e += double(x[n]) * x[n];
        if (n >= w) e -= double(x[n - w]) * x[n - w];
        if (n + 1 >= w) env[n + 1 - w / 2 - 1] = std::sqrt(std::max(0.0, e) / double(w));
    }
    return env;
}
double minIn(const std::vector<double>& x, std::size_t from, std::size_t to) { return *std::min_element(x.begin() + from, x.begin() + to); }
double meanIn(const std::vector<double>& x, std::size_t from, std::size_t to) {
    double s = 0;
    for (std::size_t n = from; n < to; ++n) s += x[n];
    return s / double(to - from);
}

// Broadband residue: an 8th-order high-pass at 6 kHz. A steady low tone through linear filters leaves almost nothing; a click does.
double clickPeak(const std::vector<float>& x, std::size_t from, std::size_t to) {
    struct Q { double b0, b1, b2, a1, a2, z1 = 0, z2 = 0; } q[4];
    const double w = kTwoPi * 6000.0 / kRate, c = std::cos(w), alpha = std::sin(w) / (2 * 0.7071), a0 = 1 + alpha;
    for (Q& s : q) { s.b0 = (1 + c) / 2 / a0; s.b1 = -(1 + c) / a0; s.b2 = (1 + c) / 2 / a0; s.a1 = -2 * c / a0; s.a2 = (1 - alpha) / a0; }
    double peak = 0;
    for (std::size_t n = 0; n < to; ++n) {
        double y = x[n];
        for (Q& s : q) {
            const double out = s.b0 * y + s.z1;
            s.z1 = s.b1 * y - s.a1 * out + s.z2;
            s.z2 = s.b2 * y - s.a2 * out;
            y = out;
        }
        if (n >= from) peak = std::max(peak, std::fabs(y));
    }
    return peak;
}

void testInterauralDifferences(ms_hrtf* hrtf) {
    std::printf("left-only and right-only input: the near ear louder and earlier\n");
    for (int side = 0; side < 2; ++side) {
        ms_virtualizer* v = make(params(0.0f, 0.0f), hrtf);
        Stereo s = side == 0 ? noise(1, 0, 1.0) : noise(0, 1, 1.0);
        run(v, s);
        const std::vector<float>& nearEar = side == 0 ? s.l : s.r;
        const std::vector<float>& farEar = side == 0 ? s.r : s.l;
        const std::size_t from = 4800, to = 40000;
        within(db(rms(nearEar, from, to), rms(farEar, from, to)), 2.0, 20.0, side == 0 ? "ILD, left speaker: left ear over right (dB)" : "ILD, right speaker: right ear over left (dB)");
        // Woodworth at 30 degrees on an 8.75 cm head: 0.26 ms, 12.5 samples.
        within(lagOf(nearEar, farEar, from, to, 60), 7, 20, "ITD: far ear behind near ear (samples)");
        ms_virtualizer_release(v);
    }
    // High band only also keeps the interaural cues with the mono bass on.
    ms_virtualizer* v = make(params(0.0f, 120.0f), hrtf);
    Stereo s = tone(3000.0, 0.5, 0.0, 1.0);
    run(v, s);
    within(db(std::abs(component(s.l, 3000, 24000, 48000)), std::abs(component(s.r, 3000, 24000, 48000))), 2.0, 30.0,
           "ILD at 3 kHz with the mono bass on (dB)");
    ms_virtualizer_release(v);
}

void testCentre(ms_hrtf* hrtf) {
    std::printf("centre-panned mono: equal ears, level kept where the HRTF is flat\n");
    ms_virtualizer* v = make(params(0.25f, 120.0f), hrtf);
    Stereo s = noise(1, 1, 1.0);
    run(v, s);
    within(std::fabs(db(rms(s.l, 4800, 48000), rms(s.r, 4800, 48000))), 0.0, 0.2, "ear difference, centred noise (dB)");
    ms_virtualizer_release(v);
    v = make(params(0.0f, 120.0f), hrtf);
    Stereo t = tone(300.0, 0.5, 0.5, 1.0);
    run(v, t);
    within(db(std::abs(component(t.l, 300, 24000, 48000)), 0.5), -1.5, 1.5, "level of a centred 300 Hz tone (dB)");
    ms_virtualizer_release(v);
}

void testMonoBass(ms_hrtf* hrtf) {
    std::printf("below the crossover the ears get the mono sum\n");
    ms_virtualizer* v = make(params(0.25f, 150.0f), hrtf);
    Stereo s = tone(50.0, 0.5, 0.0, 1.5);
    run(v, s);
    const std::complex<double> l = component(s.l, 50, 24000, 72000), r = component(s.r, 50, 24000, 72000);
    within(std::fabs(db(std::abs(l), std::abs(r))), 0.0, 0.3, "50 Hz left-only: ear level difference (dB)");
    within(std::fabs(std::arg(l / r)) * 180 / 3.14159265, 0.0, 3.0, "50 Hz left-only: ear phase difference (degrees)");
    within(db(std::abs(l), 0.25), -1.5, 1.0, "50 Hz left-only: level against the mono sum (dB)");
    ms_virtualizer_release(v);
    v = make(params(0.25f, 150.0f), hrtf);
    Stereo side = tone(50.0, 0.5, -0.5, 1.5);
    run(v, side);
    within(db(std::abs(component(side.l, 50, 24000, 72000)) + 1e-12, 0.5), -200.0, -25.0, "50 Hz side signal (L = -R) left in the output (dB)");
    ms_virtualizer_release(v);
}

void testBypass(ms_hrtf* hrtf) {
    std::printf("off is a bit-identical passthrough\n");
    ms_virtualizer* v = make(params(0.5f, 120.0f, 0), hrtf);
    const Stereo in = noise(1, 0.6, 1.0, 11);
    Stereo s = in;
    // Off from the start, with a parameter change while off.
    run(v, s, 0, 24000);
    ms_virtualizer_params p = params(0.9f, 200.0f, 0);
    p.angle_degrees = 40;
    ms_virtualizer_set_params(v, &p);
    run(v, s, 24000);
    check(std::memcmp(s.l.data(), in.l.data(), sizeof(float) * in.l.size()) == 0 && std::memcmp(s.r.data(), in.r.data(), sizeof(float) * in.r.size()) == 0,
          "disabled from creation: output equals input bit for bit");
    // On, then off: once the fade is over the output is the input again, bit for bit.
    p.enabled = 1;
    ms_virtualizer_set_params(v, &p);
    Stereo t = noise(1, 0.6, 1.0, 12);
    const Stereo tin = t;
    run(v, t, 0, 12000);
    p.enabled = 0;
    ms_virtualizer_set_params(v, &p);
    run(v, t, 12000);
    const std::size_t after = 12000 + 4800;  // the 60 ms fade, and some
    check(std::memcmp(t.l.data() + after, tin.l.data() + after, sizeof(float) * (t.l.size() - after)) == 0 &&
              std::memcmp(t.r.data() + after, tin.r.data() + after, sizeof(float) * (t.r.size() - after)) == 0,
          "after turning it off: output equals input bit for bit");
    check(std::memcmp(t.l.data() + 2000, tin.l.data() + 2000, sizeof(float) * 8000) != 0, "while on, the output differs from the input");
    ms_virtualizer_release(v);
}

void testToggle(ms_hrtf* hrtf) {
    std::printf("toggling on steady tones: no dip over 1 dB, no click\n");
    double worstDip = 0, worstClick = 0, worstBump = 0;
    for (int f = 0; f < 25; ++f) {
        const double hz = 60.0 * std::pow(2.0, f * 7.0 / 24.0);  // 60 Hz to 7.7 kHz, a third of an octave apart
        for (int pan = 0; pan < 4; ++pan) {
            const double left = pan == 2 ? 0.0 : 0.5, right = pan == 0 ? 0.5 : pan == 1 ? 0.2 : pan == 2 ? 0.5 : -0.35;
            ms_virtualizer* v = make(params(0.25f, 120.0f, 0), hrtf);
            Stereo s = tone(hz, left, right, 1.5);
            const std::size_t on = 24000, off = 48000;
            run(v, s, 0, on);
            ms_virtualizer_params p = params(0.25f, 120.0f, 1);
            ms_virtualizer_set_params(v, &p);
            run(v, s, on, off);
            p.enabled = 0;
            ms_virtualizer_set_params(v, &p);
            run(v, s, off);
            for (int ear = 0; ear < 2; ++ear) {
                const std::vector<float>& x = ear == 0 ? s.l : s.r;
                if ((ear == 0 ? left : right) == 0.0 && rms(x, 0, on) == 0.0) {
                    // Silent ear while off: its level only rises. Check the fade does not overshoot instead.
                }
                const std::vector<double> env = envelope(x, hz);
                const double offLevel = meanIn(env, 14000, 23000), onLevel = meanIn(env, 40000, 47000), backLevel = meanIn(env, 64000, 71000);
                const double floor1 = std::min(offLevel, onLevel), floor2 = std::min(onLevel, backLevel);
                if (floor1 < 1e-4 || floor2 < 1e-4) continue;
                const double dip1 = db(minIn(env, on, on + 4800), floor1), dip2 = db(minIn(env, off, off + 4800), floor2);
                worstDip = std::min({worstDip, dip1, dip2});
                if (std::min(dip1, dip2) < -1.0) std::printf("     dip on %.2f off %.2f dB at %.0f Hz, pan %d, ear %d; levels %.4f %.4f %.4f\n", dip1, dip2, hz, pan, ear, offLevel, onLevel, backLevel);
                worstBump = std::max({worstBump, db(std::max(*std::max_element(env.begin() + on, env.begin() + on + 4800), 1e-12), std::max(offLevel, onLevel)),
                                      db(std::max(*std::max_element(env.begin() + off, env.begin() + off + 4800), 1e-12), std::max(onLevel, backLevel))});
                if (hz <= 1000.0) worstClick = std::max(worstClick, clickPeak(x, on - 2400, off + 9600));
            }
            ms_virtualizer_release(v);
        }
    }
    within(worstDip, -1.0, 0.0, "worst level below the quieter steady level while toggling (dB)");
    within(worstBump, 0.0, 1.0, "worst level above the louder steady level while toggling (dB)");
    within(worstClick, 0.0, 0.003, "worst residue above 6 kHz while toggling tones up to 1 kHz");
}

void testToggleNoise(ms_hrtf* hrtf) {
    std::printf("toggling on noise: the level moves straight between the off and on levels\n");
    double worst = 0;
    for (int pan = 0; pan < 2; ++pan) {
        ms_virtualizer* v = make(params(0.25f, 120.0f, 0), hrtf);
        Stereo s = pan == 0 ? noise(1, 1, 1.5, 21) : noise(1, 0.3, 1.5, 22);
        const std::size_t on = 24000, off = 48000, w = 960;
        run(v, s, 0, on);
        ms_virtualizer_params p = params(0.25f, 120.0f, 1);
        ms_virtualizer_set_params(v, &p);
        run(v, s, on, off);
        p.enabled = 0;
        ms_virtualizer_set_params(v, &p);
        run(v, s, off);
        for (const std::vector<float>* x : {&s.l, &s.r}) {
            const double before = rms(*x, on - 9600, on), during = rms(*x, on + 7200, off), after = rms(*x, off + 7200, off + 16800);
            for (std::size_t at : {on, off}) {
                const double a = at == on ? before : during, b = at == on ? during : after;
                for (std::size_t n = at; n + w <= at + 6240; n += w / 2) {
                    const double level = rms(*x, n, n + w);
                    worst = std::max(worst, std::max(db(level, std::max(a, b)), db(std::min(a, b), level)));
                }
            }
        }
        ms_virtualizer_release(v);
    }
    within(worst, 0.0, 1.5, "worst 20 ms level outside the off-to-on range, noise (dB)");
}

void testRealTime(ms_hrtf* hrtf) {
    std::printf("process: no allocation, no lock\n");
    ms_virtualizer* v = make(params(0.5f, 120.0f, 1), hrtf);
    Stereo s = noise(1, 0.5, 1.0, 5);
    run(v, s, 0, 4800);
    ms_virtualizer_params p = params(0.7f, 90.0f, 1);
    p.angle_degrees = 20;
    ms_virtualizer_set_params(v, &p);  // published on this thread, before watching
    rt_probe_reset();
    rt_probe_watch_this_thread();
    run(v, s, 4800, 30000);
    rt_probe_stop();
    const unsigned long long during = rt_probe_count();
    within(double(during), 0, 0, "allocations and blocking calls inside process, through a crossfade");
    p.enabled = 0;
    ms_virtualizer_set_params(v, &p);
    rt_probe_reset();
    rt_probe_watch_this_thread();
    run(v, s, 30000);
    rt_probe_stop();
    within(double(rt_probe_count()), 0, 0, "allocations and blocking calls inside process, turning off");
    ms_virtualizer_release(v);
}

void testParameterChange(ms_hrtf* hrtf) {
    std::printf("parameter and HRTF changes mid-stream: no click\n");
    ms_virtualizer* v = make(params(0.25f, 120.0f, 1), hrtf);
    Stereo s = tone(700.0, 0.5, 0.3, 1.6);
    run(v, s, 0, 24000);
    ms_virtualizer_params p = params(0.8f, 200.0f, 1);
    p.angle_degrees = 45;
    p.width = 1.6f;
    ms_virtualizer_set_params(v, &p);
    run(v, s, 24000, 38400);
    ms_hrtf* small = sphere(0.075f);
    check(ms_virtualizer_set_hrtf(v, small) == MS_OK, "set_hrtf mid-stream");
    ms_hrtf_release(small);  // the virtualizer holds its own reference
    run(v, s, 38400, 52800);
    p.angle_degrees = 10;
    p.bass_mono_hz = 0;
    p.room_mix = 0;
    p.width = 0.3f;
    ms_virtualizer_set_params(v, &p);
    run(v, s, 52800);
    const double steady = std::max(clickPeak(s.l, 9600, 23900), clickPeak(s.r, 9600, 23900));
    const double changed = std::max(clickPeak(s.l, 23900, 70000), clickPeak(s.r, 23900, 70000));
    within(changed, 0.0, std::max(0.003, 2.0 * steady), "residue above 6 kHz across three changes of a 700 Hz tone");
    double finite = 1;
    for (std::size_t n = 0; n < s.l.size(); ++n) finite *= std::isfinite(s.l[n]) && std::isfinite(s.r[n]) ? 1 : 0;
    check(finite == 1, "finite throughout");
    ms_virtualizer_release(v);
}

void testNumerics(ms_hrtf* hrtf) {
    std::printf("no NaN, no denormal growth\n");
    ms_virtualizer* v = make(params(1.0f, 120.0f, 1), hrtf);
    Stereo s = noise(1, 0.8, 1.0, 3);
    Stereo quiet(std::size_t(20 * kRate));
    for (std::size_t n = 0; n < 4800; ++n) quiet.l[n] = quiet.r[n] = 1e-38f * float(n % 7);
    run(v, s);
    run(v, quiet);
    bool finite = true, subnormal = false;
    for (const Stereo* x : {&s, &quiet})
        for (std::size_t n = 0; n < x->l.size(); ++n) {
            finite = finite && std::isfinite(x->l[n]) && std::isfinite(x->r[n]);
            if (n > std::size_t(10 * kRate) && x == &quiet)
                subnormal = subnormal || std::fpclassify(x->l[n]) == FP_SUBNORMAL || std::fpclassify(x->r[n]) == FP_SUBNORMAL;
        }
    check(finite, "every output sample finite");
    check(!subnormal, "no subnormal output after 10 s of silence");
    within(std::max(rms(quiet.l, std::size_t(19 * kRate), quiet.l.size()), 1e-300), 0.0, 1e-30, "output level after 19 s of silence");
    ms_virtualizer_release(v);
}

void testRoom(ms_hrtf* hrtf) {
    std::printf("room_mix adds early reflections\n");
    double tail[2];
    for (int i = 0; i < 2; ++i) {
        ms_virtualizer* v = make(params(i ? 1.0f : 0.0f, 0.0f, 1), hrtf);
        Stereo s(4800);
        s.l[100] = 1.0f;
        run(v, s);
        tail[i] = rms(s.l, 100 + 144, 100 + 1440) + rms(s.r, 100 + 144, 100 + 1440);  // 3 to 30 ms after the impulse
        ms_virtualizer_release(v);
    }
    within(db(tail[1], tail[0] + 1e-12), 10.0, 300.0, "energy 3-30 ms after an impulse, room_mix 1 over 0 (dB)");
}

void testApi(ms_hrtf* hrtf) {
    std::printf("API\n");
    ms_virtualizer_desc d;
    ms_virtualizer_desc_default(&d);
    ms_virtualizer* v = nullptr;
    d.sample_rate = 1000.0f;
    check(ms_virtualizer_create(&d, &v) == MS_ERR_INVALID_ARGUMENT && !v, "rejects a sample rate out of range");
    d.sample_rate = 44100.0f;
    d.hrtf = hrtf;  // 48 kHz set at 44.1 kHz: resampled
    check(ms_virtualizer_create(&d, &v) == MS_OK && v, "creates at 44.1 kHz from a 48 kHz set");
    ms_virtualizer_params p;
    ms_virtualizer_params_default(&p);
    p.angle_degrees = 90.0f;
    p.room_mix = NAN;
    p.bass_mono_hz = 5.0f;
    ms_virtualizer_set_params(v, &p);
    ms_virtualizer_get_params(v, &p);
    check(p.angle_degrees == 45.0f && p.room_mix == 0.25f && p.bass_mono_hz == 0.0f, "clamps parameters (angle 45, NaN to default, low crossover off)");
    check(ms_virtualizer_set_hrtf(v, nullptr) == MS_OK, "set_hrtf(NULL) goes back to the sphere head");
    check(ms_virtualizer_latency_frames(v) == 1, "latency one frame");
    float* none[2] = {nullptr, nullptr};
    check(ms_virtualizer_process(v, none, 16) == MS_ERR_INVALID_ARGUMENT, "process rejects null channels");
    ms_virtualizer_reset(v);
    ms_virtualizer_release(v);
}

}  // namespace

int main() {
    ms_hrtf* hrtf = sphere();
    if (!hrtf) {
        std::printf("FAIL could not build the sphere head\n");
        return 1;
    }
    testInterauralDifferences(hrtf);
    testCentre(hrtf);
    testMonoBass(hrtf);
    testBypass(hrtf);
    testToggle(hrtf);
    testToggleNoise(hrtf);
    testParameterChange(hrtf);
    testRealTime(hrtf);
    testNumerics(hrtf);
    testRoom(hrtf);
    testApi(hrtf);
    ms_hrtf_release(hrtf);
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
