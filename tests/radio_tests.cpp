// Radio voice tests (marathon_spatial_radio.h). Everything renders to memory; nothing here touches a device.
#include "marathon_spatial/marathon_spatial_radio.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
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
std::vector<float> tone(double hz, double amplitude, std::size_t frames = 48000) {
    std::vector<float> x(frames);
    for (std::size_t n = 0; n < frames; ++n) x[n] = float(amplitude * std::sin(kTwoPi * hz * double(n) / kRate));
    return x;
}
// Amplitude of the component at hz over [from, to), Hann windowed.
double component(const std::vector<float>& x, double hz, std::size_t from, std::size_t to) {
    double re = 0, im = 0, norm = 0;
    for (std::size_t n = from; n < to; ++n) {
        const double w = 0.5 - 0.5 * std::cos(kTwoPi * double(n - from) / double(to - from));
        re += w * x[n] * std::cos(kTwoPi * hz * double(n) / kRate);
        im += w * x[n] * std::sin(kTwoPi * hz * double(n) / kRate);
        norm += w;
    }
    return 2 * std::sqrt(re * re + im * im) / norm;
}
double rms(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double s = 0;
    for (std::size_t n = from; n < to; ++n) s += double(x[n]) * x[n];
    return to > from ? std::sqrt(s / double(to - from)) : 0;
}
double db(double v) { return 20 * std::log10(std::max(v, 1e-12)); }
ms_radio_params quiet() {  // the band filter alone
    ms_radio_params p;
    ms_radio_params_default(&p);
    p.distortion = 0; p.hiss_db = -200; p.squelch_db = -200;
    return p;
}

void arguments() {
    ms_radio* r = nullptr;
    check(ms_radio_create(0, nullptr, &r) == MS_ERR_INVALID_ARGUMENT, "a zero rate is refused");
    check(ms_radio_create(48000, nullptr, nullptr) == MS_ERR_INVALID_ARGUMENT, "a null out pointer is refused");
    ms_radio_params p;
    ms_radio_params_default(&p);
    p.low_hz = NAN; p.high_hz = 90000; p.drive = -4;
    check(ms_radio_create(48000, &p, &r) == MS_OK && r, "out-of-range parameters are sanitised, not refused");
    within(ms_radio_response_db(r, 1000), -1.0, 0.5, "sanitised band still passes 1 kHz");
    check(ms_radio_process(r, nullptr, 4) == MS_ERR_INVALID_ARGUMENT, "null samples with frames are refused");
    ms_radio_destroy(r);
}

void band() {
    ms_radio* r = nullptr;
    const auto p = quiet();
    (void)ms_radio_create(48000, &p, &r);
    within(ms_radio_response_db(r, 1000), -0.5, 0.5, "design: 1 kHz passes");
    within(ms_radio_response_db(r, 300), -3.6, -2.4, "design: -3 dB at the lower edge");
    within(ms_radio_response_db(r, 3000), -3.6, -2.4, "design: -3 dB at the upper edge");
    within(ms_radio_response_db(r, 100), -80, -36, "design: 100 Hz down by 24 dB/octave");
    within(ms_radio_response_db(r, 10000), -80, -36, "design: 10 kHz down by 24 dB/octave");
    // The same, measured on tones through process.
    const auto measure = [&](double hz) {
        ms_radio_reset(r);
        auto x = tone(hz, 0.5);
        (void)ms_radio_process(r, x.data(), uint32_t(x.size()));
        return db(component(x, hz, x.size() / 2, x.size()) / 0.5);
    };
    within(measure(1000), -0.5, 0.5, "measured: 1 kHz tone through");
    within(measure(100), -80, -36, "measured: 100 Hz tone removed");
    within(measure(10000), -80, -36, "measured: 10 kHz tone removed");
    ms_radio_destroy(r);
}

void distortion() {
    const auto third = [](float mix, float drive) {
        ms_radio_params p = quiet();
        p.distortion = mix; p.drive = drive;
        ms_radio* r = nullptr;
        (void)ms_radio_create(48000, &p, &r);
        auto x = tone(700, 0.8);
        (void)ms_radio_process(r, x.data(), uint32_t(x.size()));
        ms_radio_destroy(r);
        return db(component(x, 2100, x.size() / 2, x.size()) / component(x, 700, x.size() / 2, x.size()));
    };
    within(third(0, 3), -200, -80, "clean: no third harmonic");
    within(third(0.3f, 3), -40, -12, "default amount: an audible third harmonic");
    check(third(1, 8) > third(0.3f, 3), "more drive and mix: more distortion");
}

void squelch() {
    ms_radio_params p;
    ms_radio_params_default(&p);
    p.distortion = 0;
    ms_radio* r = nullptr;
    (void)ms_radio_create(48000, &p, &r);
    std::vector<float> x(48000, 0.f);
    (void)ms_radio_process(r, x.data(), 4800);
    within(rms(x, 0, 4800), 0, 1e-9, "unkeyed silence stays silent");
    (void)ms_radio_key(r, 1);
    (void)ms_radio_process(r, x.data() + 4800, 14400);
    (void)ms_radio_key(r, 0);
    (void)ms_radio_process(r, x.data() + 19200, uint32_t(x.size() - 19200));
    const double burst = rms(x, 4800, 4800 + 1440), hiss = rms(x, 9600, 19200), tail = rms(x, 19200, 19200 + 2400), after = rms(x, 30000, 48000);
    within(db(hiss), -49, -43, "open channel: hiss at its -46 dB RMS out of the band");
    check(burst > 4 * hiss, "key-up: an opening burst well above the hiss");
    check(tail > 4 * hiss, "key-down: a closing burst well above the hiss");
    within(db(after), -300, -100, "after the closing burst the channel is silent");
    ms_radio_destroy(r);
}

void clip() {
    ms_radio_params p;
    ms_radio_params_default(&p);
    auto voice = tone(1000, 0.3, 24000);
    std::vector<float> a(voice.size()), b(voice.size());
    check(ms_radio_voice_clip(48000, &p, voice.data(), uint32_t(voice.size()), a.data()) == MS_OK, "clip voiced");
    check(ms_radio_voice_clip(48000, &p, voice.data(), uint32_t(voice.size()), b.data()) == MS_OK && a == b, "deterministic: same input, same output");
    auto inPlace = voice;
    (void)ms_radio_voice_clip(48000, &p, inPlace.data(), uint32_t(inPlace.size()), inPlace.data());
    check(inPlace == a, "in place gives the same");
    within(component(a, 1000, 6000, 18000) / 0.3, 0.7, 1.3, "the voice keeps its level through the band");
    // Silence in: the opening burst at the head, the closing one at the tail, both inside the clip's length.
    std::vector<float> silent(24000, 0.f), out(24000);
    (void)ms_radio_voice_clip(48000, &p, silent.data(), 24000, out.data());
    const double head = rms(out, 0, 1440), middle = rms(out, 8000, 16000), tail = rms(out, 24000 - 4800, 24000);
    check(head > 4 * middle && tail > 4 * middle, "bursts at both ends of the clip, hiss between");
    // A clip shorter than the bursts: they shrink to fit.
    std::vector<float> tiny(960, 0.f);
    check(ms_radio_voice_clip(48000, &p, tiny.data(), 960, tiny.data()) == MS_OK && rms(tiny, 0, 960) > 0, "a 20 ms clip still gets both bursts");
}
}  // namespace

int main() {
    arguments();
    band();
    distortion();
    squelch();
    clip();
    std::printf("%s (%d failure%s)\n", failures ? "FAILED" : "passed", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
