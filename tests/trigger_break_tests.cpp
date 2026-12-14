// Trigger-break prediction tests (marathon_spatial_trigger.h) on recorded-style travel curves: input reports every 4 ms (a
// DualSense over Bluetooth reports at about 250 Hz), each stamped with a little jitter, travel quantised to the report's 8 bits.
// The pulls are minimum-jerk motions (Flash and Hogan 1985: the smooth profile of a quick, aimed human movement), which is what
// a finger pulling a trigger looks like in a capture; no controller was read for these tests.
#include "marathon_spatial/marathon_spatial_trigger.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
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
struct Lcg {
    std::uint32_t s;
    double unit() { s = s * 1664525u + 1013904223u; return double(s >> 8) / double(1u << 24); }
};
// Minimum-jerk from `from` to `to` over `seconds`, starting at `start`.
double minimumJerk(double t, double start, double seconds, double from, double to) {
    const double u = std::clamp((t - start) / seconds, 0.0, 1.0);
    return from + (to - from) * (10 * u * u * u - 15 * u * u * u * u + 6 * u * u * u * u * u);
}
struct Report { double time; float travel; };
// A pull: rest, a pull to `depth` over `seconds`, a hold, a release. 4 ms reports with +-0.4 ms jitter, 8-bit travel.
std::vector<Report> pull(double depth, double seconds, std::uint32_t seed, double hold = 0.15) {
    Lcg r{seed};
    std::vector<Report> out;
    const double start = 0.1, end = start + seconds + hold;
    for (int k = 0; k * 0.004 < end + seconds + 0.1; ++k) {
        const double t = k * 0.004 + (r.unit() - 0.5) * 0.0008;
        double x = minimumJerk(t, start, seconds, 0, depth);
        if (t > end) x = minimumJerk(t, end, seconds, depth, 0);
        out.push_back({t, float(std::round(x * 255) / 255)});
    }
    return out;
}
struct Outcome { int predicted{}, confirmed{}, cancelled{}, unpredicted{}; double lead{-1}, error{}; };
Outcome run(ms_trigger_break* p, const std::vector<Report>& reports, double lead) {
    Outcome o;
    double placedAt = 0;
    ms_trigger_break_reset(p);
    for (const auto& r : reports) {
        double s = 0;
        switch (ms_trigger_break_push(p, r.time, r.travel, lead, &s)) {
        case MS_TRIGGER_PREDICT: ++o.predicted; placedAt = r.time; o.lead = s; break;
        case MS_TRIGGER_CONFIRM: ++o.confirmed; o.error = s; o.lead = r.time - placedAt; break;  // the real lead it gave
        case MS_TRIGGER_CANCEL: ++o.cancelled; break;
        case MS_TRIGGER_BREAK: ++o.unpredicted; break;
        default: break;
        }
    }
    return o;
}

void arguments() {
    ms_trigger_break* p = nullptr;
    check(ms_trigger_break_create(nullptr, nullptr) == MS_ERR_INVALID_ARGUMENT, "a null out pointer is refused");
    ms_trigger_break_params s;
    ms_trigger_break_params_default(&s);
    s.window = 99; s.arm_position = 5;
    check(ms_trigger_break_create(&s, &p) == MS_OK, "out-of-range parameters are clamped");
    check(ms_trigger_break_push(p, NAN, 0.5f, 0.03, nullptr) == MS_TRIGGER_NONE, "a non-finite time is ignored");
    ms_trigger_break_destroy(p);
}

// A quick pull (100 ms to full travel, the break 55 ms into it): predicted once, inside the asked lead, and the break comes when
// predicted.
void quickPull() {
    ms_trigger_break* p = nullptr;
    (void)ms_trigger_break_create(nullptr, &p);
    const double lead = 0.035;
    const auto o = run(p, pull(1.0, 0.1, 7), lead);
    check(o.predicted == 1 && o.confirmed == 1 && o.cancelled == 0 && o.unpredicted == 0, "quick pull: one prediction, confirmed");
    within(o.lead * 1000, 18, 41, "quick pull: lead given, ms (asked 35; a pull still speeding up comes early)");
    within(std::fabs(o.error) * 1000, 0, 6, "quick pull: |break - predicted|, ms");
    // No lead asked: nothing predicted, the break still reported.
    const auto none = run(p, pull(1.0, 0.1, 7), 0);
    check(none.predicted == 0 && none.unpredicted == 1, "no lead: the break is reported unpredicted");
    ms_trigger_break_destroy(p);
}

// A slow squeeze (0.8 s): too slow to predict safely; the break is reported when it comes, and nothing is called off.
void slowSqueeze() {
    ms_trigger_break* p = nullptr;
    (void)ms_trigger_break_create(nullptr, &p);
    const auto o = run(p, pull(1.0, 0.8, 11), 0.035);
    check(o.cancelled == 0 && (o.confirmed + o.unpredicted) == 1, "slow squeeze: one break, no prediction called off");
    ms_trigger_break_destroy(p);
}

// Pulls that stop short: far short predicts nothing; just short may predict and must then be called off (a phantom if the host's
// response had already left for the pad).
void stopsShort() {
    ms_trigger_break* p = nullptr;
    (void)ms_trigger_break_create(nullptr, &p);
    const auto far = run(p, pull(0.45, 0.15, 3), 0.035);
    check(far.predicted == 0 && far.unpredicted == 0, "an unhurried half pull (0.45 in 150 ms): nothing predicted");
    const auto near = run(p, pull(0.57, 0.06, 5), 0.035);
    check(near.confirmed == 0 && near.unpredicted == 0 && near.cancelled == near.predicted, "stops at 0.57: any prediction is called off");
    ms_trigger_break_destroy(p);
}

// Families of 400 pulls: how many shots are predicted, how early, and how many predictions turn out to be phantoms (called off: the
// finger stopped short of the break after the cue was placed). A fast pull that stops short looks, 35 ms out, like a slower one
// that goes through: no predictor can tell them apart from travel alone, so the phantom share follows how often players feint.
//   play:        nine pulls in ten are shots (depth 0.8 to 1.0), one in ten a feint (0.3 to 0.58), 50 to 200 ms; gated
//   adversarial: depth uniform in 0.4 to 1.0 (a third stop short, many just short of the break); printed, not gated
struct Family { int shots{}, predictedShots{}, phantoms{}, predictions{}, feints{}; double leadSum{}, worst{}; };
Family family(bool adversarial) {
    ms_trigger_break* p = nullptr;
    (void)ms_trigger_break_create(nullptr, &p);
    Lcg r{adversarial ? 2026u : 1130u};
    Family f;
    for (int i = 0; i < 400; ++i) {
        const bool feint = !adversarial && r.unit() < 0.1;
        const double depth = adversarial ? 0.40 + 0.60 * r.unit() : feint ? 0.30 + 0.28 * r.unit() : 0.8 + 0.2 * r.unit();
        const double seconds = 0.05 + 0.15 * r.unit();
        const auto o = run(p, pull(depth, seconds, 100 + std::uint32_t(i)), 0.035);
        const bool shot = o.confirmed + o.unpredicted > 0;
        f.shots += shot; f.feints += !shot;
        f.predictions += o.predicted; f.phantoms += o.cancelled;
        if (o.confirmed) { ++f.predictedShots; f.leadSum += o.lead; f.worst = std::max(f.worst, std::fabs(o.error)); }
    }
    std::printf("  %s family: %d shots, %d predicted (mean lead %.1f ms, worst error %.1f ms); %d short pulls, %d phantoms of %d predictions\n",
                adversarial ? "adversarial" : "play", f.shots, f.predictedShots, f.predictedShots ? 1000 * f.leadSum / f.predictedShots : 0.0,
                1000 * f.worst, f.feints, f.phantoms, f.predictions);
    ms_trigger_break_destroy(p);
    return f;
}
void families() {
    const auto f = family(false);
    within(double(f.predictedShots) / std::max(1, f.shots), 0.8, 1.0, "play: share of shots predicted");
    within(f.predictedShots ? 1000 * f.leadSum / f.predictedShots : 0, 18, 41, "play: mean lead given, ms (asked 35)");
    within(1000 * f.worst, 0, 16, "play: worst |break - predicted|, ms (tolerance 24)");
    within(double(f.phantoms) / std::max(1, f.predictions), 0, 0.1, "play: phantom share of predictions");
    const auto a = family(true);
    check(a.predictions > 0, "adversarial family ran (its phantom share is a measurement, not a gate)");
}

// After a break the predictor waits for the trigger to come back before it watches the next pull (no double prediction while
// the trigger is held down).
void rearm() {
    ms_trigger_break* p = nullptr;
    (void)ms_trigger_break_create(nullptr, &p);
    auto a = pull(1.0, 0.06, 21, 0.1);
    auto b = pull(1.0, 0.06, 22, 0.1);
    const double shift = a.back().time + 0.05;
    for (auto& r : b) r.time += shift;
    a.insert(a.end(), b.begin(), b.end());
    const auto o = run(p, a, 0.035);
    check(o.predicted == 2 && o.confirmed == 2, "two pulls, two predictions, two confirmations");
    ms_trigger_break_destroy(p);
}
}  // namespace

int main() {
    arguments();
    quickPull();
    slowSqueeze();
    stopsShort();
    families();
    rearm();
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "passed", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
