// Head pose conditioning (marathon_spatial_head.h) on synthetic sensor traces: a still head's jitter, a fast turn's lag, no drift back
// on its own, and re-centring only when asked.
#include "marathon_spatial/marathon_spatial_head.h"

#include <cmath>
#include <cstdio>
#include <random>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
constexpr double kPi = 3.14159265358979323846;
ms_quat yaw(double degrees) {
    const double h = 0.5 * degrees * kPi / 180.0;
    return {0.0f, float(std::sin(h)), 0.0f, float(std::cos(h))};
}
double yawOf(ms_quat q) { return 2.0 * std::atan2(double(q.y), double(q.w)) * 180.0 / kPi; }
}  // namespace

int main() {
    constexpr double rate = 50.0, dt = 1.0 / rate;  // a headphone motion stream's order of rate
    ms_head_filter* f = nullptr;
    check(ms_head_filter_create(nullptr, &f) == MS_OK && f, "a filter with the defaults");
    std::mt19937 rng(7);
    std::normal_distribution<double> jitter(0.0, 0.3);
    // Still at 10 degrees with 0.3 degrees of sensor jitter.
    double t = 0, rawSquares = 0, outSquares = 0;
    int n = 0;
    for (int i = 0; i < int(10 * rate); ++i, t += dt) {
        const double noise = jitter(rng);
        const double out = yawOf(ms_head_filter_push(f, yaw(10.0 + noise), t));
        if (i < int(2 * rate)) continue;
        rawSquares += noise * noise;
        outSquares += (out - 10.0) * (out - 10.0);
        ++n;
    }
    const double rawRms = std::sqrt(rawSquares / n), outRms = std::sqrt(outSquares / n);
    std::printf("  still head: jitter %.3f deg raw, %.3f deg filtered\n", rawRms, outRms);
    check(outRms < rawRms / 3, "a still head's jitter falls at least threefold");
    // A 120 degree per second turn from 10 to 100 degrees, clean.
    double worstLag = 0, angle = 10;
    for (int i = 0; angle < 100.0; ++i, t += dt) {
        angle = std::min(100.0, 10.0 + 120.0 * (i + 1) * dt);
        const double out = yawOf(ms_head_filter_push(f, yaw(angle), t));
        if (i * dt > 0.3 && angle < 100.0) worstLag = std::max(worstLag, angle - out);
    }
    double settled = 0;
    for (int i = 0; i < int(0.5 * rate); ++i, t += dt) settled = yawOf(ms_head_filter_push(f, yaw(100.0), t));
    std::printf("  120 deg/s turn: worst lag %.2f deg after the first 0.3 s; 0.5 s after it stops %.3f deg off\n", worstLag, 100.0 - settled);
    check(worstLag < 3.0, "a fast turn is followed within 3 degrees (about 25 ms at 120 deg/s)");
    check(std::fabs(100.0 - settled) < 0.5, "and settles within half a degree once the head stops");
    // A minute without moving: nothing re-centres or drifts back by itself.
    double still = 0;
    for (int i = 0; i < int(60 * rate); ++i, t += dt) still = yawOf(ms_head_filter_push(f, yaw(100.0), t));
    check(std::fabs(still - 100.0) < 0.1, "a minute still, the head stays where it is: no automatic re-centring or drift back");
    // Re-centre on request.
    ms_head_filter_recenter(f);
    const double centred = yawOf(ms_head_filter_push(f, yaw(100.0), t));
    t += dt;
    double turned = 0;
    for (int i = 0; i < int(rate); ++i, t += dt) turned = yawOf(ms_head_filter_push(f, yaw(120.0), t));
    std::printf("  after re-centre: %.3f deg, then a 20 degree turn reads %.3f deg\n", centred, turned);
    check(std::fabs(centred) < 0.1, "re-centring makes the present orientation straight ahead");
    check(std::fabs(turned - 20.0) < 0.2, "and later turns are measured from there");
    const ms_quat repeat = ms_head_filter_push(f, yaw(0.0), t - dt);
    check(std::fabs(yawOf(repeat) - turned) < 1e-3, "a time that does not advance repeats the last output");
    ms_head_filter_reset(f);
    check(std::fabs(yawOf(ms_head_filter_push(f, yaw(45.0), t)) - 45.0) < 1e-3, "after a reset the next pose passes straight through");
    ms_head_filter_destroy(f);
    ms_head_filter_params plain;
    ms_head_filter_params_default(&plain);
    plain.smoothing = 0;
    check(ms_head_filter_create(&plain, &f) == MS_OK, "a filter that does not smooth");
    double through = 0;
    for (int i = 0; i < 5; ++i, t += dt) through = yawOf(ms_head_filter_push(f, yaw(30.0 + 7.0 * i), t));
    ms_head_filter_recenter(f);
    const double plainCentred = yawOf(ms_head_filter_push(f, yaw(58.0), t));
    t += dt;
    check(std::fabs(through - 58.0) < 1e-3 && std::fabs(plainCentred) < 1e-3, "without smoothing poses pass straight through, and re-centring still works");
    ms_head_filter_destroy(f);
    ms_head_filter_params bad;
    ms_head_filter_params_default(&bad);
    bad.min_cutoff_hz = 0;
    check(ms_head_filter_create(&bad, &f) == MS_ERR_INVALID_ARGUMENT, "a zero cut-off is refused");
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
