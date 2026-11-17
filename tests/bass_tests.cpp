// Virtual bass tests. Everything renders to memory; nothing here touches a device.
#include "marathon_spatial/marathon_spatial_bass.h"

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
    std::printf("%s %-58s %.5g in [%.5g, %.5g]\n", ok ? "  ok" : "FAIL", what, actual, lo, hi);
    if (!ok) ++failures;
}
std::vector<float> tone(double hz, double amplitude, std::size_t frames = 48000) {
    std::vector<float> x(frames);
    for (std::size_t n = 0; n < frames; ++n) x[n] = float(amplitude * std::sin(kTwoPi * hz * n / kRate));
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
double db(double a, double b) { return 20 * std::log10(a / b); }
std::vector<float> run(const ms_virtual_bass_params& p, std::vector<float> left, std::vector<float>* right = nullptr, std::uint32_t block = 512) {
    ms_virtual_bass* b = nullptr;
    ms_virtual_bass_create(float(kRate), &p, &b);
    for (std::size_t at = 0; at < left.size(); at += block) {
        const std::uint32_t n = std::uint32_t(std::min<std::size_t>(block, left.size() - at));
        ms_virtual_bass_process(b, left.data() + at, right ? right->data() + at : nullptr, n);
    }
    ms_virtual_bass_destroy(b);
    return left;
}
}  // namespace

int main() {
    ms_virtual_bass_params p;
    ms_virtual_bass_params_default(&p);

    const auto loud = run(p, tone(100, 0.5)), soft = run(p, tone(100, 0.01));
    within(db(component(loud, 100), 0.5), -0.15, 0.15, "the fundamental is left as it was, dB");
    within(db(component(loud, 200), 0.5), -2.5, 0.5, "second harmonic at the fundamental's level, dB");
    within(db(component(loud, 300), 0.5 * p.harmonic[1]), -2, 1, "third harmonic at its set level, dB");
    within(db(component(loud, 400), 0.5 * p.harmonic[2]), -3, 1, "fourth harmonic at its set level, dB");
    within(db(component(loud, 500), 0.5), -200, -30, "no fifth harmonic to speak of, dB");
    within(db(component(soft, 200) / 0.01, component(loud, 200) / 0.5), -0.5, 0.5, "the balance does not change with level: 2nd, dB");
    within(db(component(soft, 300) / 0.01, component(loud, 300) / 0.5), -0.5, 0.5, "the balance does not change with level: 3rd, dB");

    const auto high = tone(1000, 0.5);
    const auto passed = run(p, high);
    double worst = 0;
    for (std::size_t n = high.size() / 2; n < high.size(); ++n) worst = std::max(worst, std::fabs(double(passed[n]) - high[n]));
    within(worst, 0, 1e-3, "a 1 kHz tone passes untouched once settled (largest difference)");

    check(run(p, std::vector<float>(4800, 0.0f)) == std::vector<float>(4800, 0.0f), "silence in, exact silence out");

    ms_virtual_bass_params off = p;
    off.amount = 0;
    const auto mixed = tone(70, 0.4);
    check(run(off, mixed) == mixed, "amount 0 with the low band kept is the identity");

    ms_virtual_bass_params pad;
    check(ms_virtual_bass_params_preset(MS_VIRTUAL_BASS_CONTROLLER, &pad) == MS_OK && pad.keep_low == 0, "controller preset removes the low band");
    const auto onPad = run(pad, tone(150, 0.5));
    within(db(component(onPad, 150), 0.5), -200, -20, "a 150 Hz tone is gone from the controller's speaker, dB");
    within(db(component(onPad, 450), 0.5 * pad.harmonic[1]), -3, 1, "and its third harmonic stands in for it, dB");
    within(db(component(run(pad, tone(3000, 0.5)), 3000), 0.5), -0.2, 0.2, "while 3 kHz keeps its level, dB");

    auto left = tone(100, 0.5), right = std::vector<float>(48000, 0.0f);
    const auto outLeft = run(p, left, &right);
    within(db(component(right, 200), component(outLeft, 200)), -0.01, 0.01, "harmonics go to both channels alike, dB");
    within(db(component(right, 100), 0.5), -200, -40, "the other channel gets no fundamental, dB");

    check(run(p, tone(100, 0.5), nullptr, 64) == run(p, tone(100, 0.5), nullptr, 48000), "block size does not change one bit");

    ms_virtual_bass* b = nullptr;
    float one = 0;
    check(ms_virtual_bass_create(100.0f, nullptr, &b) == MS_ERR_INVALID_ARGUMENT, "rejects a 100 Hz rate");
    check(ms_virtual_bass_create(48000.0f, nullptr, &b) == MS_OK && b, "null params take the default");
    check(ms_virtual_bass_process(b, nullptr, nullptr, 1) == MS_ERR_INVALID_ARGUMENT, "rejects a null channel");
    ms_virtual_bass_params wild = p;
    wild.cutoff_hz = NAN;
    wild.amount = 1e9f;
    check(ms_virtual_bass_set_params(b, &wild) == MS_OK && ms_virtual_bass_process(b, &one, nullptr, 1) == MS_OK && std::isfinite(one), "wild params are clamped");
    ms_virtual_bass_reset(b);
    ms_virtual_bass_destroy(b);

    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
