// Audio-to-haptics tests. Everything renders to memory; nothing here touches a device.
#include "marathon_spatial/marathon_spatial_haptics.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <random>
#include <vector>

namespace {

constexpr double kRate = 48000.0;
constexpr double kTwoPi = 6.283185307179586;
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

struct Output {
    std::vector<float> left, right;
    ms_audio_haptics_meter meter{};
};
using Signal = std::function<void(std::uint32_t frame, float& l, float& r)>;

Output render(const ms_audio_haptics_params& params, std::uint32_t frames, const Signal& signal, std::uint32_t channels = 1,
              std::uint32_t block = 512, const std::function<void(ms_audio_haptics*)>& prepare = {}) {
    std::vector<float> in(std::size_t(frames) * channels);
    for (std::uint32_t n = 0; n < frames; ++n) {
        float l = 0, r = 0;
        signal(n, l, r);
        in[std::size_t(n) * channels] = l;
        if (channels == 2) in[std::size_t(n) * 2 + 1] = r;
    }
    ms_audio_haptics* h = nullptr;
    if (ms_audio_haptics_create(float(kRate), &params, &h) != MS_OK) std::abort();
    if (prepare) prepare(h);
    Output out;
    out.left.resize(frames);
    out.right.resize(frames);
    for (std::uint32_t at = 0; at < frames; at += block) {
        const std::uint32_t count = std::min(block, frames - at);
        ms_audio_haptics_process(h, in.data() + std::size_t(at) * channels, channels, count, out.left.data() + at, out.right.data() + at);
    }
    ms_audio_haptics_get_meter(h, &out.meter);
    ms_audio_haptics_destroy(h);
    return out;
}

Signal tone(double hz, double amplitude) {
    return [=](std::uint32_t n, float& l, float& r) { l = r = float(amplitude * std::sin(kTwoPi * hz * n / kRate)); };
}
std::uint32_t at(double seconds) { return std::uint32_t(seconds * kRate); }

double rms(const std::vector<float>& x, std::uint32_t from, std::uint32_t to) {
    double sum = 0;
    for (std::uint32_t n = from; n < to; ++n) sum += double(x[n]) * x[n];
    return std::sqrt(sum / std::max<std::uint32_t>(1, to - from));
}
double peak(const std::vector<float>& x, std::uint32_t from, std::uint32_t to) {
    double top = 0;
    for (std::uint32_t n = from; n < to; ++n) top = std::max(top, std::fabs(double(x[n])));
    return top;
}
// Amplitude of the component at hz, by correlation over a Hann window.
double component(const std::vector<float>& x, std::uint32_t from, std::uint32_t to, double hz) {
    double re = 0, im = 0, norm = 0;
    for (std::uint32_t n = from; n < to; ++n) {
        const double w = 0.5 - 0.5 * std::cos(kTwoPi * (n - from) / double(to - from));
        re += w * x[n] * std::cos(kTwoPi * hz * n / kRate);
        im += w * x[n] * std::sin(kTwoPi * hz * n / kRate);
        norm += w;
    }
    return 2.0 * std::sqrt(re * re + im * im) / norm;
}
// Frequency from rising zero crossings.
double pitch(const std::vector<float>& x, std::uint32_t from, std::uint32_t to) {
    double first = -1, last = -1;
    int crossings = 0;
    for (std::uint32_t n = from + 1; n < to; ++n) {
        if (x[n - 1] < 0 && x[n] >= 0) {
            const double t = n - 1 + (0.0 - x[n - 1]) / (double(x[n]) - x[n - 1]);
            if (first < 0) first = t;
            last = t;
            ++crossings;
        }
    }
    return crossings > 1 ? (crossings - 1) * kRate / (last - first) : 0.0;
}

ms_audio_haptics_params defaults() {
    ms_audio_haptics_params p;
    ms_audio_haptics_params_default(&p);
    return p;
}

void basics() {
    std::printf("basics\n");
    ms_audio_haptics_params p = defaults();
    const Output silent = render(p, at(0.5), [](std::uint32_t, float& l, float& r) { l = r = 0; });
    check(peak(silent.left, 0, at(0.5)) == 0 && peak(silent.right, 0, at(0.5)) == 0, "silence in, exact silence out");
    check(silent.meter.onsets == 0, "silence has no onsets");

    std::mt19937 rng(7);
    std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
    const Output quiet = render(p, at(0.5), [&](std::uint32_t, float& l, float& r) { l = r = 0.001f * uniform(rng); });
    check(peak(quiet.left, 0, at(0.5)) == 0, "noise at -60 dB stays under the gate: exact silence");

    ms_audio_haptics_params voice;
    check(ms_audio_haptics_params_preset(MS_AUDIO_HAPTICS_VOICE, &voice) == MS_OK, "voice preset exists");
    const Output speech = render(voice, at(0.5), tone(180, 0.5));
    check(peak(speech.left, 0, at(0.5)) == 0, "voice preset never moves the hands");

    ms_audio_haptics_params loud = defaults();
    loud.drive = 8;
    const Output square = render(loud, at(0.5), [](std::uint32_t n, float& l, float& r) { l = r = (n / 300) % 2 ? 1.0f : -1.0f; });
    within(peak(square.left, 0, at(0.5)), 0.5, loud.ceiling, "a driven square wave stays under the ceiling");

    const Output a = render(p, at(1.0), tone(1500, 0.3), 1, 64), b = render(p, at(1.0), tone(1500, 0.3), 1, 48000);
    check(std::memcmp(a.left.data(), b.left.data(), a.left.size() * sizeof(float)) == 0 &&
          std::memcmp(a.right.data(), b.right.data(), a.right.size() * sizeof(float)) == 0, "block size does not change one bit");

    ms_audio_haptics* h = nullptr;
    float one = 0, l = 0, r = 0;
    check(ms_audio_haptics_create(100.0f, nullptr, &h) == MS_ERR_INVALID_ARGUMENT && h == nullptr, "rejects a 100 Hz rate");
    check(ms_audio_haptics_create(48000.0f, nullptr, nullptr) == MS_ERR_INVALID_ARGUMENT, "rejects a null result");
    check(ms_audio_haptics_create(48000.0f, nullptr, &h) == MS_OK && h, "null params take the default");
    check(ms_audio_haptics_process(h, &one, 3, 1, &l, &r) == MS_ERR_INVALID_ARGUMENT, "rejects three channels");
    check(ms_audio_haptics_process(h, nullptr, 1, 1, &l, &r) == MS_ERR_INVALID_ARGUMENT, "rejects a null input");
    check(ms_audio_haptics_set_params(h, nullptr) == MS_ERR_INVALID_ARGUMENT, "rejects null params");
    ms_audio_haptics_params bad = defaults();
    bad.crossover_hz = NAN;
    bad.ceiling = -3;
    bad.carrier_hz[1] = 1e9f;
    check(ms_audio_haptics_set_params(h, &bad) == MS_OK, "wild params are clamped, not refused");
    std::vector<float> in(4800, 0.4f), ol(4800), orr(4800);
    for (std::size_t n = 0; n < in.size(); ++n) in[n] = 0.4f * float(std::sin(kTwoPi * 900 * n / kRate));
    ms_audio_haptics_process(h, in.data(), 1, 4800, ol.data(), orr.data());
    bool finite = true;
    for (float v : ol) finite = finite && std::isfinite(v) && std::fabs(v) <= 1.0f;
    check(finite, "output stays finite and bounded after wild params");
    ms_audio_haptics_destroy(h);
    check(std::strcmp(ms_audio_haptics_preset_name(MS_AUDIO_HAPTICS_EXPLOSION), "explosion") == 0, "presets have names");
    check(ms_audio_haptics_params_preset(MS_AUDIO_HAPTICS_PRESET_COUNT, &bad) == MS_ERR_INVALID_ARGUMENT, "rejects an unknown preset");
}

void bodyAndSustain() {
    std::printf("body and sustain\n");
    ms_audio_haptics_params p = defaults();
    p.transient_gain = 0;
    const Output low = render(p, at(1.0), tone(100, 0.25));
    const double at100 = component(low.left, at(0.5), at(1.0), 100);
    within(at100, 0.2, 0.4, "a 100 Hz tone is felt at 100 Hz");
    within(rms(low.left, at(0.5), at(1.0)) * std::sqrt(2.0) / at100, 0.97, 1.05, "and at nothing else");

    double last = 0;
    const double inputs[3] = {500, 2500, 10000};
    const double lo[3] = {85, 125, 200}, hi[3] = {125, 200, 265};
    const char* names[3] = {"a 500 Hz tone is felt low", "a 2.5 kHz tone is felt in the middle", "a 10 kHz tone is felt high"};
    for (int i = 0; i < 3; ++i) {
        const Output o = render(p, at(1.0), tone(inputs[i], 0.25));
        const double hz = pitch(o.left, at(0.5), at(1.0));
        within(hz, lo[i], hi[i], names[i]);
        check(hz > last, "brighter is higher");
        last = hz;
        const double carrier = component(o.left, at(0.5), at(1.0), hz), leak = component(o.left, at(0.5), at(1.0), inputs[i]);
        within(carrier, 0.08, 0.5, "  at a level that can be felt");
        // 500 Hz sits on the body band's skirt, 20 dB down; higher tones leave nothing behind.
        within(20 * std::log10(std::max(leak, 1e-12) / carrier), -400, i == 0 ? -15 : -50, "  with little or none of the audio band left, dB");
    }

    // Loudness: 20 dB more level is 20 x exponent dB more vibration.
    const Output soft = render(p, at(1.0), tone(100, 0.01)), strong = render(p, at(1.0), tone(100, 0.1));
    within(20 * std::log10(rms(strong.left, at(0.5), at(1.0)) / rms(soft.left, at(0.5), at(1.0))), 20 * p.loudness_exponent - 1,
           20 * p.loudness_exponent + 1, "20 dB of level is 13 dB of vibration");

    // A ring keeps its own decay.
    ms_audio_haptics_params linear = p;
    linear.loudness_exponent = 1;
    const Output ring = render(linear, at(0.4), [](std::uint32_t n, float& l, float& r) {
        l = r = float(0.5 * std::exp(-(n / kRate) / 0.08) * std::sin(kTwoPi * 3000 * n / kRate));
    });
    within(rms(ring.left, at(0.21), at(0.23)) / rms(ring.left, at(0.05), at(0.07)), 0.09, 0.2, "an 80 ms ring decays as itself (e^-2 over 160 ms)");
}

void transients() {
    std::printf("transients\n");
    const ms_audio_haptics_params p = defaults();
    check(render(p, at(1.0), tone(1000, 0.3)).meter.onsets == 1, "a steady 1 kHz tone is one onset");
    check(render(p, at(1.0), tone(40, 0.5)).meter.onsets == 1, "a steady 40 Hz tone is one onset");
    check(render(p, at(1.0), tone(25, 0.5)).meter.onsets == 1, "a steady 25 Hz tone is one onset");
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
    within(render(p, at(2.0), [&](std::uint32_t, float& l, float& r) { l = r = 0.2f * uniform(rng); }).meter.onsets, 1, 2,
           "two seconds of steady noise is one onset, two at most");
    const Signal bursts = [&](std::uint32_t n, float& l, float& r) {
        const std::uint32_t phase = n % at(0.1);
        l = r = n >= at(0.05) && phase < at(0.02) ? 0.5f * uniform(rng) : 0.0f;
    };
    check(render(p, at(1.049), bursts).meter.onsets == 10, "ten bursts 100 ms apart are ten onsets");

    ms_audio_haptics_params only = p;
    only.body_gain = 0;
    only.band_gain[0] = only.band_gain[1] = only.band_gain[2] = 0;
    const Output thump = render(only, at(0.3), [](std::uint32_t n, float& l, float& r) {
        l = r = n >= at(0.05) && n < at(0.1) ? float(0.6 * std::sin(kTwoPi * 60 * (n - at(0.05)) / kRate)) : 0.0f;
    });
    const Output tick = render(only, at(0.3), [](std::uint32_t n, float& l, float& r) {
        l = r = n >= at(0.05) && n < at(0.053) ? float(0.6 * std::sin(kTwoPi * 6000 * (n - at(0.05)) / kRate)) : 0.0f;
    });
    const double thumpLow = component(thump.left, at(0.05), at(0.15), 75), thumpHigh = component(thump.left, at(0.05), at(0.15), 300);
    const double tickLow = component(tick.left, at(0.05), at(0.15), 75), tickHigh = component(tick.left, at(0.05), at(0.15), 300);
    within(thumpLow / std::max(thumpHigh, 1e-12), 3, 1e9, "a thump is a dull burst");
    within(tickHigh / std::max(tickLow, 1e-12), 3, 1e9, "a tick is a crisp burst");
    within(peak(tick.left, at(0.05), at(0.06)), 0.2, 0.95, "the burst arrives within 10 ms of the hit");
    check(peak(tick.left, 0, at(0.05)) == 0, "and not before it");
    check(peak(tick.left, at(0.2), at(0.3)) == 0, "and is over 150 ms later");

    // The steady buzz steps back for the burst.
    ms_audio_haptics_params sustain = p;
    sustain.body_gain = 0;
    sustain.transient_gain = 0;
    ms_audio_haptics_params both = sustain;
    both.transient_gain = 1e-3f;  // fires, but adds nothing that could be measured
    const Signal step = [](std::uint32_t n, float& l, float& r) {
        l = r = float((n < at(0.5) ? 0.02 : 0.5) * std::sin(kTwoPi * 2000 * n / kRate));
    };
    const Output plain = render(sustain, at(0.8), step), ducked = render(both, at(0.8), step);
    within(rms(ducked.left, at(0.505), at(0.515)) / rms(plain.left, at(0.505), at(0.515)), 0.45, 0.75, "sustain ducks 3 to 6 dB under an onset");
    within(rms(ducked.left, at(0.7), at(0.8)) / rms(plain.left, at(0.7), at(0.8)), 0.98, 1.02, "and is back 200 ms later");
}

void hands() {
    std::printf("hands\n");
    ms_audio_haptics_params p = defaults();
    p.transient_gain = 0;
    const Output mono = render(p, at(0.5), tone(150, 0.3));
    check(std::memcmp(mono.left.data(), mono.right.data(), mono.left.size() * sizeof(float)) == 0, "mono input: both hands the same");

    const Signal right = [](std::uint32_t n, float& l, float& r) {
        const float s = float(std::sin(kTwoPi * 150 * n / kRate));
        l = 0.1f * s;
        r = 0.4f * s;
    };
    const Output leaning = render(p, at(0.5), right, 2);
    within(rms(leaning.right, at(0.25), at(0.5)) / rms(leaning.left, at(0.25), at(0.5)), 3, 9, "a sound to the right is felt in the right hand");
    within(leaning.meter.pan, 0.9, 1.0, "meter reports the balance");

    const Signal hard = [](std::uint32_t n, float& l, float& r) {
        l = float(0.4 * std::sin(kTwoPi * 150 * n / kRate));
        r = 0;
    };
    const Output left = render(p, at(0.5), hard, 2);
    within(rms(left.right, at(0.25), at(0.5)) / rms(left.left, at(0.25), at(0.5)), p.far_hand_floor - 0.02, p.far_hand_floor + 0.03,
           "the far hand keeps its floor");

    ms_audio_haptics_params narrow = p;
    narrow.width = 0;
    const Output centred = render(narrow, at(0.5), hard, 2);
    within(rms(centred.right, at(0.25), at(0.5)) / rms(centred.left, at(0.25), at(0.5)), 0.999, 1.001, "width 0 keeps the hands equal");

    const Output steered = render(p, at(0.5), tone(150, 0.3), 1, 512, [](ms_audio_haptics* h) { ms_audio_haptics_set_direction(h, -1, 1); });
    within(rms(steered.left, at(0.25), at(0.5)) / rms(steered.right, at(0.25), at(0.5)), 6, 9, "a direction from the host places a mono source");
    const Output overruled = render(p, at(0.5), right, 2, 512, [](ms_audio_haptics* h) { ms_audio_haptics_set_direction(h, -1, 1); });
    within(rms(overruled.left, at(0.25), at(0.5)) / rms(overruled.right, at(0.25), at(0.5)), 6, 9, "and overrules the input's own balance");

    // Equal power: a centred source and a hard-panned one carry about the same energy.
    const double centre = rms(mono.left, at(0.25), at(0.5)), side = rms(steered.left, at(0.25), at(0.5));
    const double far = rms(steered.right, at(0.25), at(0.5));
    within(10 * std::log10((side * side + far * far) / (2 * centre * centre)), -1.5, 1.5, "panning keeps the total energy, dB");
}

void retuning() {
    std::printf("retuning\n");
    ms_audio_haptics_params p = defaults();
    ms_audio_haptics* h = nullptr;
    ms_audio_haptics_create(float(kRate), &p, &h);
    std::vector<float> in(at(0.5)), l(in.size()), r(in.size());
    for (std::size_t n = 0; n < in.size(); ++n) in[n] = float(0.3 * std::sin(kTwoPi * 120 * n / kRate));
    ms_audio_haptics_process(h, in.data(), 1, std::uint32_t(in.size()), l.data(), r.data());
    const double before = rms(l, at(0.25), at(0.5));
    p.body_gain = 0.5f;
    ms_audio_haptics_set_params(h, &p);
    ms_audio_haptics_process(h, in.data(), 1, std::uint32_t(in.size()), l.data(), r.data());
    within(rms(l, at(0.25), at(0.5)) / before, 0.45, 0.6, "new params take effect at the next block");
    p.resonance_db = -12;
    p.resonance_hz = 120;
    ms_audio_haptics_set_params(h, &p);
    const double flat = rms(l, at(0.25), at(0.5));
    ms_audio_haptics_process(h, in.data(), 1, std::uint32_t(in.size()), l.data(), r.data());
    within(20 * std::log10(rms(l, at(0.25), at(0.5)) / flat), -12.5, -10.5, "the actuator equaliser cuts its resonance, dB");
    ms_audio_haptics_reset(h);
    ms_audio_haptics_meter m;
    ms_audio_haptics_get_meter(h, &m);
    check(m.onsets == 0 && m.left == 0, "reset clears the meter");
    ms_audio_haptics_destroy(h);

    for (int preset = 0; preset < MS_AUDIO_HAPTICS_PRESET_COUNT; ++preset) {
        ms_audio_haptics_params q;
        ms_audio_haptics_params_preset(ms_audio_haptics_preset(preset), &q);
        std::mt19937 rng(preset + 1);
        std::uniform_real_distribution<float> uniform(-1.0f, 1.0f);
        const Output o = render(q, at(0.5), [&](std::uint32_t n, float& a, float& b) { a = b = (n / 4800) % 2 ? uniform(rng) : 0.0f; });
        bool ok = true;
        for (float v : o.left) ok = ok && std::isfinite(v) && std::fabs(v) <= q.ceiling;
        check(ok, ms_audio_haptics_preset_name(ms_audio_haptics_preset(preset)));
    }
}

}  // namespace

int main() {
    basics();
    bodyAndSustain();
    transients();
    hands();
    retuning();
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
