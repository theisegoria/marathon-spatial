// SPDX-License-Identifier: Apache-2.0
// Head tracking latency, offline: a synthetic head turns (ramps between holds and sinusoids, 100 to 400 degrees per second), its poses
// reach the engine late and sampled like a headphone sensor's, and a fake output with a known buffer and device latency times every
// render call on a synthetic host clock. The direction heard is recovered from the rendered binaural signal (the interaural level
// difference of short windows, mapped to yaw through a static calibration) and aligned with the true head trajectory by
// cross-correlation: that delay is the motion-to-sound latency the ears would get. The engine's own estimate
// (ms_engine_get_head_latency) must agree within a block, and prediction must reduce the angular error. Rigid-sphere HRTF, no files,
// no device.
#include <mach/mach_time.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>

#include "marathon_spatial/marathon_spatial.h"

namespace {

int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr float kRate = 48000.0f;
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr std::uint32_t kWindow = 256, kHop = 32;

double ticksPerSecond() {
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    return 1e9 * tb.denom / tb.numer;
}
const double kTicks = ticksPerSecond();
std::uint64_t ticks(double seconds) { return static_cast<std::uint64_t>(std::llround(seconds * kTicks)); }

ms_quat yaw(double degrees) {
    const double h = 0.5 * degrees * kDeg;
    return {0.0f, static_cast<float>(std::sin(h)), 0.0f, static_cast<float>(std::cos(h))};
}

struct Rig {
    ms_engine* engine = nullptr;
    explicit Rig(std::uint32_t block, ms_hrtf* sphere) {
        ms_engine_desc d;
        ms_engine_desc_default(&d);
        d.block_frames = block;
        d.sample_rate = kRate;
        ms_engine_create(&d, &engine);
        ms_engine_set_hrtf(engine, sphere);
        std::vector<float> noise(static_cast<std::size_t>(kRate) * 4);
        std::uint32_t r = 2024;
        for (float& v : noise) {
            r = r * 1664525u + 1013904223u;
            v = static_cast<float>((r >> 8) / 16777216.0 - 0.5);
        }
        ms_buffer b;
        ms_buffer_create(engine, noise.data(), noise.size(), 1, kRate, &b);
        ms_source s;
        ms_source_create(engine, &s);
        ms_source_params p;
        ms_source_params_default(&p);
        p.position = {0.0f, 0.0f, -2.0f};
        p.distance_model = MS_DISTANCE_NONE;
        p.doppler = 0.0f;
        p.propagation_delay = 0;
        ms_source_set_params(engine, s, &p);
        ms_source_set_buffer(engine, s, b, 0, 1);
        ms_source_play(engine, s, 0);
        ms_engine_commit(engine);
    }
    ~Rig() { ms_engine_destroy(engine); }
};

// Interaural level difference of each window, dB, right over left.
std::vector<double> ild(const std::vector<float>& l, const std::vector<float>& r) {
    std::vector<double> out;
    for (std::size_t at = 0; at + kWindow <= l.size(); at += kHop) {
        double el = 1e-20, er = 1e-20;
        for (std::size_t i = at; i < at + kWindow; ++i) {
            el += double(l[i]) * l[i];
            er += double(r[i]) * r[i];
        }
        out.push_back(10.0 * std::log10(er / el));
    }
    return out;
}

// Static calibration: the mean ILD at each yaw, -60 to 60 degrees.
struct Calibration {
    std::vector<double> yawDeg, ildDb;
    bool monotonic = true;
    double toYaw(double db) const {
        // ILD falls as the head turns left (the source moves right of the head... either way, the table is monotonic): interpolate.
        const bool rising = ildDb.back() > ildDb.front();
        for (std::size_t i = 1; i < ildDb.size(); ++i) {
            const double a = ildDb[i - 1], b = ildDb[i];
            if ((rising && db <= b) || (!rising && db >= b)) {
                const double t = std::clamp((db - a) / (b - a), 0.0, 1.0);
                return yawDeg[i - 1] + t * (yawDeg[i] - yawDeg[i - 1]);
            }
        }
        return yawDeg.back();
    }
};

Calibration calibrate(ms_hrtf* sphere) {
    Calibration c;
    Rig rig(128, sphere);
    std::vector<float> l(9600), r(9600);
    for (int deg = -60; deg <= 60; deg += 5) {
        ms_head_set_orientation_at(rig.engine, yaw(deg), 0);
        ms_engine_render(rig.engine, l.data(), r.data(), 4800);  // Settle.
        ms_engine_render(rig.engine, l.data(), r.data(), 9600);
        const auto w = ild(l, r);
        double sum = 0;
        for (double v : w) sum += v;
        c.yawDeg.push_back(deg);
        c.ildDb.push_back(sum / double(w.size()));
    }
    for (std::size_t i = 2; i < c.ildDb.size(); ++i)
        if ((c.ildDb[i] - c.ildDb[i - 1]) * (c.ildDb[1] - c.ildDb[0]) <= 0) c.monotonic = false;
    return c;
}

struct Scenario {
    std::uint32_t block = 256;
    std::uint32_t bufferFrames = 512;   // The output's IO buffer.
    std::uint32_t latencyFrames = 480;  // Device, stream and safety offset after the buffer.
    double sensorHz = 100.0;            // Pose rate.
    double transport = 0.015;           // Sensor to host delivery delay, seconds.
    double noiseDeg = 0.0;              // Sensor jitter.
    double seconds = 4.0;
    bool predict = false;
    float smoothingMs = -1.0f;          // Prediction's velocity smoothing; below 0 the default.
    float windowMs = -1.0f;             // Prediction's velocity window; below 0 the default.
    float kneeDegS = -1.0f;             // Prediction's slow-turn knee; below 0 the default.
    std::function<double(double)> head;  // Yaw in degrees at time t (seconds from the start).
};

struct Result {
    double measuredMs = 0;  // Cross-correlation delay between the true and the heard trajectory.
    double rmsErrorDeg = 0; // Heard yaw against the true yaw at the moment it is heard.
    ms_head_latency stats{};
};

Result run(const Scenario& s, ms_hrtf* sphere, const Calibration& cal) {
    Rig rig(s.block, sphere);
    ms_head_prediction pp;
    ms_head_prediction_default(&pp);
    pp.enabled = s.predict ? 1 : 0;
    if (s.smoothingMs >= 0.0f) pp.smoothing_ms = s.smoothingMs;
    if (s.windowMs >= 0.0f) pp.window_ms = s.windowMs;
    if (s.kneeDegS >= 0.0f) pp.knee_deg_s = s.kneeDegS;
    ms_engine_set_head_prediction(rig.engine, &pp);
    const double t0 = 1000.0;  // The synthetic host clock's start, seconds.
    const std::uint32_t N = s.bufferFrames;
    const auto calls = static_cast<std::uint32_t>(s.seconds * kRate / N);
    std::vector<float> L(std::size_t(calls) * N), R(std::size_t(calls) * N);
    std::mt19937 rng(7);
    std::normal_distribution<double> jitter(0.0, s.noiseDeg);
    const double period = 1.0 / s.sensorHz;
    std::uint64_t nextPose = 0;
    bool reset = false;
    for (std::uint32_t k = 0; k < calls; ++k) {
        const double now = double(k) * N / kRate;  // Seconds since t0: this call's render time.
        // Every pose the host has received by now, stamped with when the sensor measured it.
        for (;; ++nextPose) {
            const double measured = double(nextPose) * period;
            if (measured + s.transport > now) break;
            const double deg = s.head(measured) + (s.noiseDeg > 0 ? jitter(rng) : 0.0);
            ms_head_set_orientation_at(rig.engine, yaw(deg), ticks(t0 + measured));
        }
        if (!reset && now >= 0.5) {  // Count only after the warm-up.
            ms_engine_reset_head_latency(rig.engine);
            reset = true;
        }
        ms_engine_set_render_timing(rig.engine, ticks(t0 + now), ticks(t0 + now + double(N) / kRate), s.latencyFrames);
        ms_engine_render(rig.engine, L.data() + std::size_t(k) * N, R.data() + std::size_t(k) * N, N);
    }
    Result res;
    ms_engine_get_head_latency(rig.engine, &res.stats);

    // Output frame n reaches the ear at (N + latency + n) / rate after t0.
    const auto w = ild(L, R);
    std::vector<double> earTime, heard;
    for (std::size_t i = 0; i < w.size(); ++i) {
        const double centre = double(i * kHop) + 0.5 * kWindow;
        const double t = (double(N) + s.latencyFrames + centre) / kRate;
        if (t < 0.6) continue;
        earTime.push_back(t);
        heard.push_back(cal.toYaw(w[i]));
    }
    // The delay that best aligns the heard trajectory with the true one: the peak of their normalised cross-correlation.
    const auto correlate = [&](double tau) {
        double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
        const double n = double(heard.size());
        for (std::size_t i = 0; i < heard.size(); ++i) {
            const double a = heard[i], b = s.head(earTime[i] - tau);
            sa += a; sb += b; saa += a * a; sbb += b * b; sab += a * b;
        }
        const double cov = sab - sa * sb / n, va = saa - sa * sa / n, vb = sbb - sb * sb / n;
        return cov / std::sqrt(std::max(va * vb, 1e-30));
    };
    double best = -2, bestTau = 0;
    for (double tau = -0.05; tau <= 0.2; tau += 0.00025) {
        const double c = correlate(tau);
        if (c > best) { best = c; bestTau = tau; }
    }
    res.measuredMs = bestTau * 1e3;
    double sq = 0;
    for (std::size_t i = 0; i < heard.size(); ++i) {
        const double e = heard[i] - s.head(earTime[i]);
        sq += e * e;
    }
    res.rmsErrorDeg = std::sqrt(sq / double(heard.size()));
    return res;
}

// Holds and ramps: 0.25 s still, a turn of 60 degrees at speed, 0.25 s still, back, from -30 to 30 degrees.
std::function<double(double)> ramps(double degPerSecond) {
    const double ramp = 60.0 / degPerSecond, hold = 0.25, cycle = 2 * (hold + ramp);
    return [=](double t) {
        double u = std::fmod(std::max(t, 0.0), cycle);
        if (u < hold) return -30.0;
        u -= hold;
        if (u < ramp) return -30.0 + degPerSecond * u;
        u -= ramp;
        if (u < hold) return 30.0;
        u -= hold;
        return 30.0 - degPerSecond * u;
    };
}

// A sinusoid of 35 degrees whose peak speed is degPerSecond.
std::function<double(double)> sine(double degPerSecond) {
    const double a = 35.0, f = degPerSecond / (2 * kPi * a);
    return [=](double t) { return a * std::sin(2 * kPi * f * t); };
}

}  // namespace

int main() {
    ms_hrtf* sphere = nullptr;
    ms_hrtf_create_sphere(0.0875f, kRate, &sphere);
    const Calibration cal = calibrate(sphere);
    std::printf("calibration: ILD %.2f dB at -60, %.2f at 0, %.2f at 60 degrees\n", cal.ildDb.front(), cal.ildDb[cal.ildDb.size() / 2], cal.ildDb.back());
    check(cal.monotonic, "the static ILD is monotonic in yaw over +-60 degrees, so it can stand for direction");

    // 1. Without prediction the harness and the engine's estimate agree within a block, for each motion, block and output.
    struct Case { const char* name; double speed; bool sine; std::uint32_t block, buffer, latency; double sensorHz, transport; };
    const Case cases[] = {
        {"ramps 100 deg/s, block 256, buffer 512, device 10 ms", 100, false, 256, 512, 480, 100, 0.015},
        {"ramps 200 deg/s, block 128, buffer 256, device 10 ms", 200, false, 128, 256, 480, 100, 0.015},
        {"ramps 400 deg/s, block 256, buffer 512, device 10 ms", 400, false, 256, 512, 480, 100, 0.015},
        {"sine 100 deg/s, block 256, buffer 512, device 10 ms", 100, true, 256, 512, 480, 100, 0.015},
        {"sine 400 deg/s, block 128, buffer 256, device 5 ms", 400, true, 128, 256, 240, 100, 0.015},
        {"sine 250 deg/s, block 256, buffer 1024, device 20 ms, 25 Hz poses, 40 ms transport", 250, true, 256, 1024, 960, 25, 0.040},
    };
    for (const Case& c : cases) {
        Scenario s;
        s.block = c.block;
        s.bufferFrames = c.buffer;
        s.latencyFrames = c.latency;
        s.sensorHz = c.sensorHz;
        s.transport = c.transport;
        s.head = c.sine ? sine(c.speed) : ramps(c.speed);
        const Result r = run(s, sphere, cal);
        const double blockMs = 1e3 * c.block / kRate;
        std::printf("  %s:\n    measured %.2f ms; engine mean %.2f, p95 %.2f, max %.2f, last %.2f (age %.2f + ear %.2f) over %llu blocks; rms error %.2f deg\n",
                    c.name, r.measuredMs, r.stats.mean_ms, r.stats.p95_ms, r.stats.max_ms, r.stats.last_ms, r.stats.pose_age_ms,
                    r.stats.render_to_ear_ms, static_cast<unsigned long long>(r.stats.blocks), r.rmsErrorDeg);
        check(r.stats.blocks > 0 && r.stats.prediction_ms == 0.0f, "blocks counted, nothing predicted");
        check(std::fabs(r.measuredMs - r.stats.mean_ms) <= blockMs, "the engine's mean motion-to-sound latency is the measured one within a block");
        check(r.stats.p95_ms >= r.stats.mean_ms && r.stats.max_ms >= r.stats.p95_ms, "mean <= p95 <= max");
    }

    // 2. Prediction: the angular error between the heard and the true direction falls, across speeds and both motions, with sensor
    //    jitter of 0.2 degrees.
    double errorOff = 0, errorOn = 0;
    int better = 0, total = 0;
    for (const bool isSine : {true, false}) {
        for (const double speed : {100.0, 200.0, 400.0}) {
            for (const double hz : {100.0, 25.0}) {
                Scenario s;
                s.head = isSine ? sine(speed) : ramps(speed);
                s.noiseDeg = 0.2;
                s.sensorHz = hz;
                s.transport = hz < 50 ? 0.03 : 0.015;
                const Result off = run(s, sphere, cal);
                s.predict = true;
                const Result on = run(s, sphere, cal);
                std::printf("  %s %3.0f deg/s, %3.0f Hz poses: rms error %.2f -> %.2f deg with prediction (horizon %.1f ms); delay %.2f -> %.2f ms\n",
                            isSine ? "sine " : "ramps", speed, hz, off.rmsErrorDeg, on.rmsErrorDeg, on.stats.prediction_ms, off.measuredMs, on.measuredMs);
                errorOff += off.rmsErrorDeg;
                errorOn += on.rmsErrorDeg;
                better += on.rmsErrorDeg < off.rmsErrorDeg;
                ++total;
                if (isSine && (hz >= 100 || speed <= 200)) check(on.rmsErrorDeg < 0.6 * off.rmsErrorDeg, "prediction cuts the error on a smooth turn by more than 40 %");
                check(on.rmsErrorDeg < off.rmsErrorDeg, "prediction lowers the error");
                check(on.stats.mean_ms == on.stats.mean_ms && std::fabs(on.stats.mean_ms - off.stats.mean_ms) < 1.0,
                      "the latency estimate is the same with prediction on: it reports the pipeline, not the residual");
            }
        }
    }
    std::printf("  mean rms error: %.2f deg without prediction, %.2f with; better in %d of %d\n", errorOff / total, errorOn / total, better, total);
    check(errorOn < errorOff, "prediction lowers the mean angular error over every motion");

    // 3. Contract: untimed poses are rendered but neither counted nor predicted; a stale pose is not extrapolated; reset clears;
    //    calls without timing fall back to the host clock; the canceller has its own statistics.
    {
        Rig rig(256, sphere);
        std::vector<float> l(256), r(256);
        ms_head_set_orientation_at(rig.engine, yaw(20), 0);
        ms_engine_render(rig.engine, l.data(), r.data(), 256);
        ms_head_latency st{};
        check(ms_engine_get_head_latency(rig.engine, &st) == MS_OK && st.blocks == 0, "an untimed pose is not counted");
        // A pose 1 s old at render: counted, held, not predicted.
        ms_head_set_orientation_at(rig.engine, yaw(10), ticks(100.0));
        ms_head_set_orientation_at(rig.engine, yaw(20), ticks(100.01));
        ms_engine_set_render_timing(rig.engine, ticks(101.01), ticks(101.01), 0);
        ms_engine_render(rig.engine, l.data(), r.data(), 256);
        ms_engine_get_head_latency(rig.engine, &st);
        check(st.blocks == 1 && std::fabs(st.pose_age_ms - 1000.0f) < 0.1f && st.prediction_ms == 0.0f, "a pose a second old is counted and held");
        check(std::fabs(st.render_to_ear_ms - (st.last_ms - st.pose_age_ms)) < 0.01f, "motion-to-sound is age plus render-to-ear");
        ms_engine_reset_head_latency(rig.engine);
        ms_head_set_orientation(rig.engine, yaw(5));  // The legacy setter: stamped now, never predicted.
        ms_engine_set_output_latency(rig.engine, 0.01f);
        ms_engine_render(rig.engine, l.data(), r.data(), 256);
        ms_engine_get_head_latency(rig.engine, &st);
        std::printf("    legacy pose without timing: %.2f ms (age %.3f, ear %.2f)\n", st.last_ms, st.pose_age_ms, st.render_to_ear_ms);
        check(st.blocks == 1 && st.prediction_ms == 0.0f && st.pose_age_ms >= 0.0f && st.pose_age_ms < 50.0f && st.render_to_ear_ms >= 15.0f,
              "after a reset, a legacy pose on the host clock: one buffer plus the output latency, not predicted");
        ms_head_prediction bad;
        ms_head_prediction_default(&bad);
        bad.max_horizon_ms = 400;
        check(ms_engine_set_head_prediction(rig.engine, &bad) == MS_ERR_INVALID_ARGUMENT, "a horizon past 250 ms is refused");
        check(ms_engine_get_head_latency(rig.engine, nullptr) == MS_ERR_INVALID_ARGUMENT, "NULL is refused");

        ms_crosstalk_params xp;
        ms_crosstalk_params_default(&xp);
        xp.enabled = 1;
        check(ms_engine_set_crosstalk_at(rig.engine, &xp, ticks(200.0)) == MS_OK, "a canceller with a timed head position");
        ms_engine_commit(rig.engine);
        ms_engine_set_render_timing(rig.engine, ticks(200.1), ticks(200.105), 480);
        ms_engine_render(rig.engine, l.data(), r.data(), 256);
        ms_head_latency cs{};
        ms_engine_get_canceller_latency(rig.engine, &cs);
        const float expectEar = 5.0f + 10.0f + 1e3f * float(ms_engine_crosstalk_latency_frames(rig.engine)) / kRate;
        std::printf("    canceller: %.2f ms (age %.2f, ear %.2f, expected ear %.2f)\n", cs.last_ms, cs.pose_age_ms, cs.render_to_ear_ms, expectEar);
        check(cs.blocks >= 1 && std::fabs(cs.pose_age_ms - 100.0f) < 0.1f && std::fabs(cs.render_to_ear_ms - expectEar) < 0.1f,
              "the canceller's latency: the position's age plus buffer, device and its own modelling delay");
    }

    // Velocity smoothing against sensor jitter: the trade between following a turn and wobbling when still (printed, for the default).
    for (const float window : {2.0f, 20.0f}) {
        for (const float knee : {0.0f, 30.0f, 60.0f}) {
            const float smoothing = 8.0f;
            double moving = 0, still = 0;
            for (const double hz : {100.0, 25.0}) {
                Scenario s;
                s.predict = true;
                s.smoothingMs = smoothing;
                s.windowMs = window;
                s.kneeDegS = knee;
                s.sensorHz = hz;
                s.transport = hz < 50 ? 0.03 : 0.015;
                s.noiseDeg = 0.2;
                s.head = sine(200);
                moving += run(s, sphere, cal).rmsErrorDeg;
                s.head = ramps(200);
                moving += run(s, sphere, cal).rmsErrorDeg;
                s.noiseDeg = 0.5;
                s.head = [](double) { return 10.0; };
                still += run(s, sphere, cal).rmsErrorDeg;
            }
            std::printf("  window %4.1f ms, knee %2.0f deg/s, smoothing %.0f ms: moving (sine and ramps 200 deg/s, 0.2 deg jitter) %.2f deg, still (0.5 deg jitter) %.2f deg\n",
                        window, knee, smoothing, moving / 4, still / 2);
        }
    }

    // 4. A still head with sensor jitter: prediction must not turn noise into wobble.
    {
        Scenario s;
        s.noiseDeg = 0.5;
        s.head = [](double) { return 10.0; };
        const Result off = run(s, sphere, cal);
        s.predict = true;
        const Result on = run(s, sphere, cal);
        std::printf("  still head, 0.5 deg jitter: rms error %.2f -> %.2f deg with prediction\n", off.rmsErrorDeg, on.rmsErrorDeg);
        check(on.rmsErrorDeg < off.rmsErrorDeg + 0.5, "jitter on a still head is not amplified past half a degree");
    }

    ms_hrtf_release(sphere);
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
