// Output dynamics tests: BS.1770-4 meter calibration, night mode, bypass, linked gain, normalisation, parameter checks.
#include "marathon_spatial/marathon_spatial_dynamics.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
void within(double v, double lo, double hi, const char* what) {
    const bool ok = v >= lo && v <= hi;
    std::printf("%s %-60s %.4f in [%.4g, %.4g]\n", ok ? "  ok" : "FAIL", what, v, lo, hi);
    if (!ok) ++failures;
}

struct Noise {
    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    double b[7]{};
    double white() {
        state ^= state << 13; state ^= state >> 7; state ^= state << 17;
        return (double(state >> 11) / double(1ull << 53)) * 2.0 - 1.0;
    }
    // Paul Kellet's pink filter: within 0.05 dB of -3 dB per octave above 10 Hz.
    double pink() {
        const double w = white();
        b[0] = 0.99886 * b[0] + w * 0.0555179; b[1] = 0.99332 * b[1] + w * 0.0750759; b[2] = 0.96900 * b[2] + w * 0.1538520;
        b[3] = 0.86650 * b[3] + w * 0.3104856; b[4] = 0.55000 * b[4] + w * 0.5329522; b[5] = -0.7616 * b[5] - w * 0.0168980;
        const double y = b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362;
        b[6] = w * 0.115926;
        return y * 0.11;
    }
};

double rmsDb(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double e = 0;
    for (std::size_t n = from; n < to; ++n) e += double(x[n]) * x[n];
    return 10.0 * std::log10(e / double(to - from) + 1e-30);
}

// Runs two channels through in blocks of 256.
void run(ms_dynamics* d, std::vector<float>& l, std::vector<float>& r) {
    for (std::size_t at = 0; at < l.size(); at += 256) {
        const std::uint32_t n = std::uint32_t(std::min<std::size_t>(256, l.size() - at));
        float* ch[2] = {l.data() + at, r.data() + at};
        ms_dynamics_process(d, ch, 2, n);
    }
}

ms_loudness meterSine(float rate, double amplitude, bool both, double seconds) {
    ms_dynamics* d = nullptr;
    ms_dynamics_create(rate, 2, &d);
    const std::size_t n = std::size_t(rate * seconds);
    std::vector<float> l(n), r(n, 0.0f);
    for (std::size_t i = 0; i < n; ++i) l[i] = float(amplitude * std::sin(2.0 * 3.141592653589793 * 1000.0 * double(i) / rate));
    if (both) r = l;
    run(d, l, r);
    ms_loudness m{};
    ms_dynamics_get_loudness(d, &m);
    ms_dynamics_destroy(d);
    return m;
}

std::vector<float> pinkAt(double rmsDbfs, std::size_t n, std::uint64_t seed) {
    Noise noise;
    noise.state ^= seed;
    std::vector<float> x(n);
    double e = 0;
    for (std::size_t i = 0; i < n; ++i) { x[i] = float(noise.pink()); e += double(x[i]) * x[i]; }
    const double scale = std::pow(10.0, rmsDbfs / 20.0) / std::sqrt(e / double(n));
    for (float& v : x) v = float(v * scale);
    return x;
}
}  // namespace

int main() {
    std::printf("BS.1770-4 meter\n");
    {
        // The standard's calibration: a 0 dBFS 1 kHz sine in one channel reads -3.01 LKFS, so -20 dBFS reads -23.01.
        const ms_loudness m = meterSine(48000.0f, 0.1, false, 5.0);
        within(m.integrated_lufs, -23.11, -22.91, "1 kHz sine at -20 dBFS, left only, 48 kHz: integrated");
        within(m.momentary_lufs, -23.11, -22.91, "  momentary");
        within(m.short_term_lufs, -23.11, -22.91, "  short-term");
        const ms_loudness m44 = meterSine(44100.0f, 0.1, false, 5.0);
        within(m44.integrated_lufs, -23.11, -22.91, "same at 44.1 kHz");
        const ms_loudness m96 = meterSine(96000.0f, 0.1, false, 5.0);
        within(m96.integrated_lufs, -23.11, -22.91, "same at 96 kHz");
        const ms_loudness both = meterSine(48000.0f, 0.1, true, 5.0);
        within(both.integrated_lufs, -20.10, -19.90, "in both channels: 3 dB more");
        const ms_loudness quiet = meterSine(48000.0f, 0.0001, false, 3.0);
        check(std::isinf(quiet.integrated_lufs) && quiet.momentary_lufs < -70.0f, "-80 dBFS stays under the absolute gate");
    }
    {
        // Pink noise at -20 dBFS RMS in both channels: about -20 + 3 (two channels) - 0.7, give or take K-weighting's tilt.
        ms_dynamics* d = nullptr;
        ms_dynamics_create(48000.0f, 2, &d);
        std::vector<float> l = pinkAt(-20.0, 48000 * 10, 1), r = pinkAt(-20.0, 48000 * 10, 2);
        run(d, l, r);
        ms_loudness m{};
        ms_dynamics_get_loudness(d, &m);
        within(m.integrated_lufs, -19.0, -16.0, "pink noise -20 dBFS RMS, both channels: integrated");
        within(m.short_term_lufs - m.integrated_lufs, -0.5, 0.5, "  short-term agrees with integrated");
        within(m.momentary_lufs - m.integrated_lufs, -1.0, 1.0, "  momentary agrees with integrated");
        // Gating: 10 s of noise then 10 s at -60 dB lower. The quiet part is under the relative gate: integrated barely moves.
        std::vector<float> l2 = pinkAt(-80.0, 48000 * 10, 3), r2 = pinkAt(-80.0, 48000 * 10, 4);
        run(d, l2, r2);
        ms_loudness g{};
        ms_dynamics_get_loudness(d, &g);
        within(g.integrated_lufs - m.integrated_lufs, -0.1, 0.1, "quiet tail is gated out of integrated");
        ms_dynamics_reset_loudness(d);
        std::vector<float> l3(256), r3(256);
        run(d, l3, r3);
        ms_dynamics_get_loudness(d, &g);
        check(std::isinf(g.integrated_lufs), "reset clears integrated");
        ms_dynamics_destroy(d);
    }

    std::printf("Night mode\n");
    {
        ms_dynamics_params night;
        ms_dynamics_params_preset(MS_DYNAMICS_NIGHT, &night);
        for (const double amplitude : {0.003, 0.5}) {
            ms_dynamics* d = nullptr;
            ms_dynamics_create(48000.0f, 2, &d);
            ms_dynamics_set_params(d, &night);
            const std::size_t n = 48000 * 2;
            std::vector<float> l(n), r;
            for (std::size_t i = 0; i < n; ++i) l[i] = float(amplitude * std::sin(2.0 * 3.141592653589793 * 440.0 * double(i) / 48000.0));
            r = l;
            const std::vector<float> in = l;
            run(d, l, r);
            const double change = rmsDb(l, n / 2, n) - rmsDb(in, n / 2, n);
            if (amplitude < 0.01) within(change, 10.0, 15.0, "quiet passage (-53 dBFS RMS) comes up, dB");
            else within(change, -15.0, -5.0, "loud passage (-9 dBFS RMS) goes down, dB");
            ms_dynamics_destroy(d);
        }
    }

    std::printf("Bypass\n");
    {
        ms_dynamics* d = nullptr;
        ms_dynamics_create(48000.0f, 2, &d);
        std::vector<float> l = pinkAt(-12.0, 48000, 5), r = pinkAt(-12.0, 48000, 6);
        const std::vector<float> l0 = l, r0 = r;
        run(d, l, r);
        check(l == l0 && r == r0, "never set: bit-identical");
        ms_dynamics_params night;
        ms_dynamics_params_preset(MS_DYNAMICS_NIGHT, &night);
        ms_dynamics_set_params(d, &night);
        run(d, l, r);
        check(l != l0, "on: the signal changes");
        ms_dynamics_set_params(d, nullptr);
        std::vector<float> fl(256), fr(256);
        float* ch[2] = {fl.data(), fr.data()};
        for (int b = 0; b < 20; ++b) ms_dynamics_process(d, ch, 2, 256);  // the 100 ms glide back to dry
        l = l0; r = r0;
        run(d, l, r);
        check(l == l0 && r == r0, "set to NULL: bit-identical again after the 100 ms glide");
        ms_dynamics_destroy(d);
    }

    std::printf("Switching mid-play\n");
    {
        // A steady tone at -40 dBFS, where Cinematic without makeup is unity gain: switching on, then off, must not dip. RMS over
        // a whole number of the tone's periods (at least 5 ms), slid across 100 ms around each switch, against the steady level.
        ms_dynamics_params p;
        ms_dynamics_params_preset(MS_DYNAMICS_CINEMATIC, &p);
        p.makeup_db = 0.0f;
        double worstAll = 0;
        for (const int period : {48, 64, 100, 160, 240, 96}) {
            ms_dynamics* d = nullptr;
            ms_dynamics_create(48000.0f, 2, &d);
            const std::size_t n = 48000 * 3, onAt = 256 * 188, offAt = 256 * 375;
            std::vector<float> l(n), r(n);
            for (std::size_t i = 0; i < n; ++i) l[i] = r[i] = float(0.01 * std::sin(2.0 * 3.141592653589793 * double(i % period) / period));
            for (std::size_t at = 0; at < n; at += 256) {
                if (at == onAt) ms_dynamics_set_params(d, &p);
                if (at == offAt) ms_dynamics_set_params(d, nullptr);
                float* ch[2] = {l.data() + at, r.data() + at};
                // The last block is short: three seconds is not a whole number of 256s, and a full one would run off both vectors.
                ms_dynamics_process(d, ch, 2, std::uint32_t(std::min<std::size_t>(256, n - at)));
            }
            const std::size_t window = std::size_t(period) * ((240 + period - 1) / period);
            const double steady = rmsDb(l, 24000, 24000 + window);
            double worst = 0;
            for (const std::size_t at : {onAt, offAt})
                for (std::size_t from = at - 2400; from + window < at + 2400; from += 8)
                    worst = std::min(worst, rmsDb(l, from, from + window) - steady);
            std::printf("       %5.0f Hz: deepest dip %.3f dB\n", 48000.0 / period, worst);
            worstAll = std::min(worstAll, worst);
            ms_dynamics_destroy(d);
        }
        within(worstAll, -1.0, 0.5, "deepest dip switching on and off, any tone, dB");
    }

    std::printf("Linked gain\n");
    {
        // A lateral source: the right ear a quarter of the left. With one gain for both ears the ratio holds sample for sample.
        ms_dynamics* d = nullptr;
        ms_dynamics_create(48000.0f, 2, &d);
        ms_dynamics_params night;
        ms_dynamics_params_preset(MS_DYNAMICS_NIGHT, &night);
        ms_dynamics_set_params(d, &night);
        std::vector<float> l = pinkAt(-10.0, 48000 * 2, 7), r(l.size());
        for (std::size_t i = 0; i < l.size(); ++i) r[i] = 0.25f * l[i];
        run(d, l, r);
        double worst = 0, peak = 0;
        for (std::size_t i = 256; i < l.size(); ++i) {
            worst = std::max(worst, std::fabs(double(r[i]) - 0.25 * l[i]));
            peak = std::max(peak, std::fabs(double(l[i])));
        }
        within(worst / peak, 0.0, 1e-6, "left/right ratio kept (worst error over peak)");
        ms_loudness m{};
        ms_dynamics_get_loudness(d, &m);
        within(m.gain_reduction_db, -40.0, -3.0, "  while compressing, dB");
        ms_dynamics_destroy(d);
    }

    std::printf("Normalisation\n");
    for (const auto& [level, target] : {std::pair{-38.0, -23.0f}, std::pair{-8.0, -16.0f}}) {
        ms_dynamics* d = nullptr;
        ms_dynamics_create(48000.0f, 2, &d);
        ms_dynamics_params p;
        ms_dynamics_params_preset(MS_DYNAMICS_OFF, &p);
        p.normalise = 1;
        p.target_lufs = target;
        p.normalise_seconds = 3.0f;
        p.max_boost_db = 20.0f;
        p.max_cut_db = 20.0f;
        ms_dynamics_set_params(d, &p);
        std::vector<float> l = pinkAt(level, 48000 * 40, 8), r = pinkAt(level, 48000 * 40, 9);
        run(d, l, r);
        ms_loudness m{};
        ms_dynamics_get_loudness(d, &m);
        char what[96];
        std::snprintf(what, sizeof what, "pink at %.0f dBFS RMS toward %.0f LUFS: short-term after 40 s", level, double(target));
        within(m.short_term_lufs, target - 1.0, target + 1.0, what);
        std::printf("       normalisation gain %.2f dB\n", double(m.normalisation_db));
        ms_dynamics_destroy(d);
    }
    {
        // Limited range: far too quiet, the boost stops at its limit.
        ms_dynamics* d = nullptr;
        ms_dynamics_create(48000.0f, 2, &d);
        ms_dynamics_params p;
        ms_dynamics_params_preset(MS_DYNAMICS_OFF, &p);
        p.normalise = 1;
        p.normalise_seconds = 2.0f;
        p.max_boost_db = 6.0f;
        ms_dynamics_set_params(d, &p);
        std::vector<float> l = pinkAt(-50.0, 48000 * 30, 10), r = pinkAt(-50.0, 48000 * 30, 11);
        run(d, l, r);
        ms_loudness m{};
        ms_dynamics_get_loudness(d, &m);
        within(m.normalisation_db, 5.8, 6.0, "boost held at max_boost_db (6)");
        ms_dynamics_destroy(d);
    }

    std::printf("Parameters\n");
    {
        ms_dynamics_params p;
        bool presets = true;
        for (int i = 0; i < MS_DYNAMICS_PRESET_COUNT; ++i)
            presets = presets && ms_dynamics_params_preset(ms_dynamics_preset(i), &p) == MS_OK && ms_dynamics_params_validate(&p) == MS_OK;
        check(presets, "every preset is valid");
        check(ms_dynamics_params_preset(MS_DYNAMICS_PRESET_COUNT, &p) == MS_ERR_INVALID_ARGUMENT, "unknown preset refused");
        check(ms_dynamics_params_validate(nullptr) == MS_ERR_INVALID_ARGUMENT, "null params refused");
        ms_dynamics_params_preset(MS_DYNAMICS_NIGHT, &p);
        ms_dynamics_params bad = p; bad.ratio = 0.5f;
        check(ms_dynamics_params_validate(&bad) == MS_ERR_INVALID_ARGUMENT, "ratio under 1 refused");
        bad = p; bad.threshold_db = NAN;
        check(ms_dynamics_params_validate(&bad) == MS_ERR_INVALID_ARGUMENT, "NaN threshold refused");
        bad = p; bad.lookahead_ms = 20.0f;
        check(ms_dynamics_params_validate(&bad) == MS_ERR_INVALID_ARGUMENT, "look-ahead over 10 ms refused");
        bad = p; bad.target_lufs = 0.0f;
        check(ms_dynamics_params_validate(&bad) == MS_ERR_INVALID_ARGUMENT, "target above -5 LUFS refused");
        bad = p; bad.attack_ms = INFINITY;
        check(ms_dynamics_params_validate(&bad) == MS_ERR_INVALID_ARGUMENT, "infinite attack refused");
        ms_dynamics* d = nullptr;
        check(ms_dynamics_create(48000.0f, 0, &d) == MS_ERR_INVALID_ARGUMENT && !d, "no channels refused");
        check(ms_dynamics_create(48000.0f, 33, &d) == MS_ERR_INVALID_ARGUMENT, "33 channels refused");
        check(ms_dynamics_create(1000.0f, 2, &d) == MS_ERR_INVALID_ARGUMENT, "1 kHz rate refused");
        ms_dynamics_create(48000.0f, 2, &d);
        check(ms_dynamics_set_params(d, &bad) == MS_ERR_INVALID_ARGUMENT, "set_params refuses invalid params");
        check(ms_dynamics_set_params(d, nullptr) == MS_OK, "set_params takes NULL (off)");
        ms_loudness m{};
        check(ms_dynamics_get_loudness(d, &m) == MS_OK && std::isinf(m.momentary_lufs), "nothing read yet: -inf");
        ms_dynamics_destroy(d);
        check(ms_engine_set_dynamics(nullptr, &p) == MS_ERR_INVALID_ARGUMENT, "engine: null engine refused");
        check(ms_engine_get_loudness(nullptr, &m) == MS_ERR_INVALID_ARGUMENT, "engine: null engine refused for loudness");
    }

    std::printf("Engine\n");
    {
        ms_engine_desc desc;
        ms_engine_desc_default(&desc);
        ms_engine* engine = nullptr;
        if (ms_engine_create(&desc, &engine) == MS_OK) {
            ms_dynamics_params p;
            ms_dynamics_params_preset(MS_DYNAMICS_CINEMATIC, &p);
            check(ms_engine_set_dynamics(engine, &p) == MS_OK, "engine takes dynamics");
            std::vector<float> l(desc.block_frames), r(desc.block_frames);
            for (int b = 0; b < 400; ++b) ms_engine_render(engine, l.data(), r.data(), desc.block_frames);
            ms_loudness m{};
            check(ms_engine_get_loudness(engine, &m) == MS_OK && std::isinf(m.integrated_lufs), "engine meters its (silent) output");
            check(ms_engine_set_dynamics(engine, nullptr) == MS_OK && ms_engine_reset_loudness(engine) == MS_OK, "engine: off and reset");
            ms_engine_destroy(engine);
        } else {
            std::printf("  -- engine could not be made here; engine checks skipped\n");
        }
    }

    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
