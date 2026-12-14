// SPDX-License-Identifier: Apache-2.0
// Failure precursors (marathon_spatial_precursor.h): acoustic emission of a loaded element as sound and touch.
#include "marathon_spatial/marathon_spatial_precursor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <new>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr std::uint32_t kControlFrames = 64;  // rates are recomputed on this grid of the instance's own clock
constexpr std::uint32_t kVoices = 24;
constexpr std::uint32_t kWarning = MS_PRECURSOR_WARNING_VOICES;

float finite(float v, float fallback) noexcept { return std::isfinite(v) ? v : fallback; }
float clampf(float v, float lo, float hi, float fallback) noexcept { return std::clamp(finite(v, fallback), lo, hi); }

// xorshift32: deterministic, never zero.
struct Random {
    std::uint32_t s{1};
    std::uint32_t next() noexcept { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    double unit() noexcept { return (double(next() >> 8) + 0.5) * (1.0 / 16777216.0); }  // (0, 1)
    double between(double lo, double hi) noexcept { return lo + (hi - lo) * unit(); }
    double exponential() noexcept { return -std::log(unit()); }
    float noise() noexcept { return float(2.0 * unit() - 1.0); }
};

struct Rule { float weight, onset, maxRate, slip, yield, duration; };
struct MaterialDefaults {
    Rule voice[kWarning];  // creak, ping, groan, crackle, fibre snap
    float hold, felicity, memberHz, bodyHz;
};
// Onsets follow acoustic-emission practice: concrete from about 0.4 of its strength, timber about half, rope and cable
// about half of the rated break, steel near yield, glass just before it goes. Rates and lengths are presentation values
// for the listening and feel pass (they are what the ear and the hand can still count, tens per second at most).
constexpr MaterialDefaults kDefaults[MS_PRECURSOR_MATERIAL_COUNT] = {
    // TIMBER: joints creak (stick-slip), fibres tick, the beam groans low, fibres part near the end.
    {{{1.0f, .45f, 6, .8f, .3f, .25f}, {0, .9f, 0, 0, 0, .05f}, {.4f, .6f, .6f, 0, 0, 1.0f}, {.5f, .7f, 25, 0, 1.0f, .03f},
      {.8f, .8f, 4, 0, 1.5f, .04f}}, .25f, .4f, 45, 900},
    // STEEL: bolts slip into bearing and ping, the member groans at its mode, yield pings; slip creaks at plates.
    {{{.3f, .7f, 3, 1.0f, 0, .15f}, {1.0f, .7f, 8, 1.0f, 2.0f, .08f}, {1.0f, .5f, 1.2f, 0, .5f, 1.2f}, {.2f, .85f, 10, 0, 1.0f, .02f},
      {0, .9f, 0, 0, 0, .04f}}, .2f, .5f, 55, 2800},
    // ALUMINIUM: as steel, lighter and higher.
    {{{.3f, .7f, 3, 1.0f, 0, .12f}, {.8f, .7f, 8, 1.0f, 2.0f, .06f}, {.9f, .5f, 1.2f, 0, .5f, 1.0f}, {.2f, .85f, 10, 0, 1.0f, .02f},
      {0, .9f, 0, 0, 0, .04f}}, .2f, .5f, 70, 3600},
    // CONCRETE: micro-cracking crackle from 0.4, a low rumble of the loaded member.
    {{{0, .9f, 0, 0, 0, .1f}, {0, .9f, 0, 0, 0, .05f}, {.3f, .7f, .5f, 0, .3f, 1.5f}, {1.0f, .4f, 60, 0, 1.5f, .04f},
      {0, .9f, 0, 0, 0, .03f}}, .3f, .6f, 35, 1800},
    // MASONRY: mortar joints grind (slow stick-slip), units crackle.
    {{{.6f, .55f, 3, 1.0f, 0, .3f}, {0, .9f, 0, 0, 0, .05f}, {.25f, .75f, .4f, 0, .2f, 1.5f}, {1.0f, .45f, 40, 0, 1.5f, .04f},
      {0, .9f, 0, 0, 0, .03f}}, .3f, .6f, 30, 1200},
    // STEEL_CABLE: strands seat and creak, the line sings higher as it tightens, wires break with a ping.
    {{{.4f, .5f, 4, 1.0f, 0, .2f}, {1.0f, .65f, 6, .5f, 2.0f, .1f}, {1.0f, .4f, 1.0f, 0, .3f, 1.0f}, {0, .9f, 0, 0, 0, .02f},
      {0, .9f, 0, 0, 0, .04f}}, .25f, .5f, 90, 3200},
    // FIBRE_ROPE: creaks as it stretches over itself, yarns part one by one.
    {{{1.0f, .4f, 5, 1.0f, .3f, .3f}, {0, .9f, 0, 0, 0, .05f}, {.5f, .5f, .8f, 0, 0, 1.0f}, {.4f, .7f, 15, 0, .8f, .02f},
      {1.0f, .6f, 8, 0, 2.0f, .05f}}, .3f, .5f, 70, 1100},
    // CHAIN: links grind and settle with a clink.
    {{{.8f, .5f, 4, 1.0f, 0, .2f}, {.8f, .6f, 6, 1.0f, 1.5f, .12f}, {.3f, .6f, .5f, 0, 0, 1.0f}, {0, .9f, 0, 0, 0, .02f},
      {0, .9f, 0, 0, 0, .04f}}, .2f, .5f, 60, 2400},
    // GLASS: almost no warning: fine high ticks just before it goes.
    {{{0, .9f, 0, 0, 0, .1f}, {.5f, .9f, 5, 0, 1.5f, .05f}, {0, .9f, 0, 0, 0, 1.0f}, {1.0f, .85f, 30, 0, 2.0f, .015f},
      {0, .9f, 0, 0, 0, .03f}}, .1f, .3f, 120, 4500},
};

ms_precursor_params sanitised(const ms_precursor_params& in) noexcept {
    ms_precursor_params d;
    const auto material = (std::uint32_t(in.material) < MS_PRECURSOR_MATERIAL_COUNT) ? in.material : MS_PRECURSOR_STEEL;
    ms_precursor_params_default(material, &d);
    ms_precursor_params p = in;
    p.material = material;
    for (std::uint32_t v = 0; v < kWarning; ++v) {
        auto& r = p.voice[v];
        const auto& q = d.voice[v];
        r.weight = clampf(r.weight, 0, 4, q.weight);
        r.onset = clampf(r.onset, 0, .99f, q.onset);
        r.max_rate_hz = clampf(r.max_rate_hz, 0, 200, q.max_rate_hz);
        r.slip_share = clampf(r.slip_share, 0, 10, q.slip_share);
        r.yield_share = clampf(r.yield_share, 0, 10, q.yield_share);
        r.duration_s = clampf(r.duration_s, .002f, 4, q.duration_s);
    }
    p.hold_share = clampf(p.hold_share, 0, 1, d.hold_share);
    p.felicity = clampf(p.felicity, 0, 1, d.felicity);
    p.rate_reference_per_s = clampf(p.rate_reference_per_s, 1e-4f, 100, d.rate_reference_per_s);
    p.slip_reference_m_s = clampf(p.slip_reference_m_s, 1e-5f, 10, d.slip_reference_m_s);
    p.slip_threshold_m_s = clampf(p.slip_threshold_m_s, 0, 10, d.slip_threshold_m_s);
    p.yield_reference_per_s = clampf(p.yield_reference_per_s, 1e-5f, 100, d.yield_reference_per_s);
    p.member_frequency_hz = clampf(p.member_frequency_hz, 5, 2000, d.member_frequency_hz);
    p.body_frequency_hz = clampf(p.body_frequency_hz, 50, 12000, d.body_frequency_hz);
    p.rate_smoothing_ms = clampf(p.rate_smoothing_ms, 0, 2000, d.rate_smoothing_ms);
    p.audio_gain = clampf(p.audio_gain, 0, 16, d.audio_gain);
    p.haptic_gain = clampf(p.haptic_gain, 0, 16, d.haptic_gain);
    if (!p.seed) p.seed = d.seed;
    return p;
}

void expect(const ms_precursor_params& p, const ms_precursor_drive& in, ms_precursor_expectation& out) noexcept {
    out = {};
    const float u = clampf(in.utilisation, 0, 1, 0);
    const float y = clampf(in.yielded_fraction, 0, 1, 0);
    const float rise = clampf(in.utilisation_rate_per_s / p.rate_reference_per_s, 0, 4, 0);  // Kaiser: only rising load
    const float slipSpeed = finite(in.slip_speed_m_s, 0);
    const float slip = slipSpeed > p.slip_threshold_m_s ? std::min(slipSpeed / p.slip_reference_m_s, 4.f) : 0.f;
    const float growth = clampf(in.yield_rate_per_s / p.yield_reference_per_s, 0, 4, 0);
    const float accel = .25f / (1.25f - u);  // grows as 1 / (1 - u) (time-to-failure law), 1 at the rated limit
    const float hold = p.hold_share;
    float most = 0;
    for (std::uint32_t v = 0; v < kWarning; ++v) {
        const auto& r = p.voice[v];
        if (r.weight <= 0 || r.max_rate_hz <= 0) continue;
        const float onset = r.onset * (1 - p.felicity * y);  // Felicity: damage lowers the onset
        const float share = std::clamp((u - onset) / std::max(1 - onset, 1e-3f), 0.f, 1.f);
        const float load = share * (hold * share + (1 - hold) * rise) * accel;
        const float rate = r.weight * r.max_rate_hz * (load + r.slip_share * slip + r.yield_share * growth);
        out.rate_hz[v] = rate;
        float level = 0;
        if (share > 0) level = .15f + .85f * std::sqrt(share) * (.5f + .5f * std::min(1.f, rise + hold * share));
        if (r.slip_share > 0 && slip > 0) level = std::max(level, .2f + .6f * std::min(1.f, slip));
        if (r.yield_share > 0 && growth > 0) level = std::max(level, .3f + .7f * std::min(1.f, growth));
        out.intensity[v] = rate > 0 ? std::min(1.f, level * std::min(1.f, .5f + .5f * r.weight)) : 0.f;
        most = std::max(most, share);
    }
    out.urgency = std::min(1.f, most * (.5f + .5f * accel));
    out.groan_hz = in.compression ? p.member_frequency_hz * std::sqrt(std::max(.04f, 1 - u))  // f0 sqrt(1 - P / Pcr)
                                  : p.member_frequency_hz * std::sqrt(std::max(.05f, u));     // string: f ~ sqrt(T)
}

// A tactile frequency for a tone: octaves into 30 to 90 Hz, where the hand is most sensitive and the actuator follows.
double tactile(double hz) noexcept {
    if (!(hz > 0)) return 60;
    while (hz > 90) hz *= .5;
    while (hz < 30) hz *= 2;
    return hz;
}

struct Voice {
    bool active{};
    bool sound{};  // synthesise its audio
    std::uint8_t kind{};
    std::uint32_t age{}, length{};
    float amp{}, freq{}, duration{};
    double phase{}, phase2{};
    float pulse{};             // creak: the pulse train's phase, 0 to 1
    float tapLeft{}, tapAmp{}; // haptic tap in progress: samples left, its level
    float tapLength{};
    float tapHz{};
    // Two resonators for the creak (y = 2 r cos w y1 - r^2 y2 + x).
    float c1{}, c2{}, r1a{}, r1b{}, s1a{}, s1b{}, r2a{}, r2b{}, s2a{}, s2b{};
    std::uint32_t clicks{}, nextClick{}, burst{};
    float burstAmp{}, hp{}, lp{};
    float glide{};  // groan: the frequency now, following the member
    Random rng;
};

}  // namespace

struct ms_precursor {
    double rate{48000};
    ms_precursor_params params{};
    // State on the instance clock: the latest and the one before it at a different frame.
    ms_precursor_state state{};
    float prevU{}, prevY{};
    std::uint64_t curFrame{}, prevFrame{};
    bool hasState{}, hasPrev{};
    float rawURate{}, rawYRate{};
    ms_precursor_drive drive{};
    ms_precursor_expectation expectation{};
    std::uint64_t frames{};
    std::array<double, kWarning> integral{}, threshold{};
    std::array<Voice, kVoices> voices{};
    Random rng;
    bool failed{}, pendingFail{};
    std::uint8_t failBehaviour{};
    float failIntensity{};
    std::array<std::uint32_t, MS_PRECURSOR_VOICE_COUNT> counts{};
    std::uint32_t dropped{}, stolen{};

    void reseed() noexcept {
        rng.s = params.seed ? params.seed : 1;
        for (std::uint32_t v = 0; v < kWarning; ++v) { integral[v] = 0; threshold[v] = rng.exponential(); }
    }
    void control() noexcept {
        const double dt = double(kControlFrames) / rate;
        const double k = params.rate_smoothing_ms > 0 ? 1.0 - std::exp(-dt / (params.rate_smoothing_ms * 1e-3)) : 1.0;
        drive.utilisation = state.utilisation;
        drive.yielded_fraction = state.yielded_fraction;
        drive.slip_speed_m_s = state.slip_speed_m_s;
        drive.compression = state.compression;
        drive.utilisation_rate_per_s += float((rawURate - drive.utilisation_rate_per_s) * k);
        drive.yield_rate_per_s += float((rawYRate - drive.yield_rate_per_s) * k);
        expect(params, drive, expectation);
        if (failed) for (auto& r : expectation.rate_hz) r = 0;
    }
    Voice* allocate() noexcept {
        Voice* best = nullptr;
        for (auto& v : voices) if (!v.active) return &v;
        for (auto& v : voices) if (!best || v.age * (1.f - v.amp) > best->age * (1.f - best->amp)) best = &v;
        ++stolen;
        return best;
    }
    void resonator(float hz, float q, float& a, float& b) const noexcept {
        const double w = kTwoPi * std::min<double>(hz, rate * .45) / rate, r = std::exp(-kPi * (hz / q) / rate);
        a = float(2 * r * std::cos(w));
        b = float(-r * r);
    }
    void spawn(std::uint32_t kind, std::uint32_t frame, ms_precursor_event* events, std::uint32_t capacity, std::uint32_t& count) noexcept {
        const auto& p = params;
        const float urgency = expectation.urgency;
        Voice& v = *allocate();
        v = Voice{};
        v.active = true;
        v.kind = std::uint8_t(kind);
        v.sound = (p.audio_synth_mask >> kind) & 1u;
        v.rng.s = rng.next() | 1u;
        const float base = kind < kWarning ? expectation.intensity[kind] : failIntensity;
        const float dur = kind < kWarning ? p.voice[kind].duration_s : .6f;
        float amp = base, freq = 0, length = dur;
        switch (kind) {
        case MS_PRECURSOR_CREAK: {
            // Stick-slip: a heavier load sticks longer and slips harder (fewer, bigger pulses); faster sliding slips more often.
            const float slip = std::min(4.f, drive.slip_speed_m_s / p.slip_reference_m_s);
            const float share = std::clamp((drive.utilisation - p.voice[0].onset) / (1 - p.voice[0].onset), 0.f, 1.f);
            freq = float(std::clamp(45.0 * (1 + .5 * slip) / (1 + 1.5 * share), 12.0, 180.0) * v.rng.between(.85, 1.15));
            length = float(dur * v.rng.between(.6, 1.4) * (1 + share));
            amp *= float(v.rng.between(.7, 1));
            resonator(p.body_frequency_hz * float(v.rng.between(.9, 1.1)), 14, v.r1a, v.r1b);
            resonator(p.body_frequency_hz * 2.3f * float(v.rng.between(.9, 1.1)), 18, v.r2a, v.r2b);
            v.pulse = .999f;  // first slip at once
            break;
        }
        case MS_PRECURSOR_PING:
            freq = float(p.body_frequency_hz * v.rng.between(.8, 1.25));
            length = float(dur * v.rng.between(.7, 1.3));
            amp *= float(v.rng.between(.7, 1));
            break;
        case MS_PRECURSOR_GROAN:
            freq = expectation.groan_hz;
            v.glide = freq;
            length = float(dur * v.rng.between(.7, 1.4));
            amp *= float(v.rng.between(.8, 1));
            break;
        case MS_PRECURSOR_CRACKLE: {
            // Power-law magnitudes, N(>m) ~ m^-b, with b falling from 1.6 to 1.0 as failure nears (the b-value drop).
            const double b = 1.6 - .6 * urgency;
            const double m = std::pow(v.rng.unit(), -1.0 / b);
            amp = float(std::min(1.0, base * std::min(2.5, .55 * std::sqrt(m))));
            freq = float(p.body_frequency_hz * v.rng.between(1.5, 3.0));
            length = float(dur * v.rng.between(.6, 1.5));
            v.clicks = 2 + std::uint32_t(10 * amp * v.rng.unit());
            v.nextClick = 0;
            break;
        }
        case MS_PRECURSOR_FIBRE_SNAP:
            freq = float(p.body_frequency_hz * v.rng.between(2.5, 4.0));
            length = float(dur * v.rng.between(.7, 1.3));
            amp *= float(v.rng.between(.75, 1));
            break;
        default:
            freq = 55;
            length = .6f;
            break;
        }
        v.amp = std::clamp(amp, 0.f, 1.f);
        v.freq = freq;
        v.duration = length;
        // Groans and creaks end with their envelope; rings and clicks get a tail.
        const float tail = kind == MS_PRECURSOR_GROAN || kind == MS_PRECURSOR_CREAK ? .05f : kind == MS_PRECURSOR_FAILURE ? .3f : 4 * length;
        v.length = std::uint32_t((length + tail) * rate) + 1;
        ++counts[kind];
        if (count < capacity && events) {
            auto& e = events[count++];
            e = {};
            e.frame = frame;
            e.voice = std::uint8_t(kind);
            e.behaviour = kind == MS_PRECURSOR_FAILURE ? failBehaviour : 0;
            e.intensity = v.amp;
            e.frequency_hz = freq;
            e.duration_s = length;
        } else ++dropped;
    }
    void tap(Voice& v, float amp, float hz, float seconds) const noexcept {
        v.tapAmp = amp; v.tapHz = hz; v.tapLength = float(seconds * rate); v.tapLeft = v.tapLength;
    }
    float tapSample(Voice& v) const noexcept {
        if (v.tapLeft <= 0) return 0;
        const float t = (v.tapLength - v.tapLeft) / float(rate);
        const float env = std::sin(float(kPi) * (1 - v.tapLeft / v.tapLength));
        v.tapLeft -= 1;
        return v.tapAmp * env * std::sin(float(kTwoPi) * v.tapHz * t);
    }
    // One sample of one voice: audio into a, touch into h.
    void render(Voice& v, float& a, float& h) noexcept {
        const double t = double(v.age) / rate;
        const double dur = std::max(1e-3f, v.duration);
        a = 0; h = 0;
        switch (v.kind) {
        case MS_PRECURSOR_CREAK: {
            const double env = t < dur ? std::sin(kPi * t / dur) : 0.0;
            const double f = v.freq * (1 + .3 * (t / dur - .5));  // a creak bends as it goes
            v.pulse += float(f / rate);
            float x = 0;
            if (v.pulse >= 1 && env > 0) {
                v.pulse -= 1;
                const float jitter = float(v.rng.between(.6, 1));
                x = float(v.amp * env * jitter);
                tap(v, x, float(std::clamp(f * 3, 120.0, 260.0)), std::min(.006, .45 / f));
            }
            const float y1 = v.r1a * v.s1a + v.r1b * v.s1b + x * .25f; v.s1b = v.s1a; v.s1a = y1;
            const float y2 = v.r2a * v.s2a + v.r2b * v.s2b + x * .12f; v.s2b = v.s2a; v.s2a = y2;
            a = y1 + y2;
            h = tapSample(v);
            break;
        }
        case MS_PRECURSOR_PING: {
            const double tau = dur * .5;
            const double env = std::exp(-t / tau);
            v.phase += kTwoPi * v.freq / rate;
            v.phase2 += kTwoPi * v.freq * 2.756 / rate;  // free bar: second mode 2.756 times the first
            a = float(v.amp * .5 * env * (std::sin(v.phase) + .45 * std::exp(-t / (tau * .35)) * std::sin(v.phase2)));
            const double ht = std::exp(-t / .003);
            h = t < .012 ? float(v.amp * ht * std::sin(kTwoPi * 250 * t)) : 0.f;
            break;
        }
        case MS_PRECURSOR_GROAN: {
            const double attack = std::min(.25 * dur, .25), release = std::min(.35 * dur, .4);
            double env = std::min(1.0, t / attack);
            if (t > dur - release) env *= std::max(0.0, (dur - t) / release);
            // Follow the member's frequency now, slowly, with a little wander.
            const float target = expectation.groan_hz > 0 ? expectation.groan_hz : v.freq;
            v.glide += float((target - v.glide) * (1 - std::exp(-1 / (.3 * rate))));
            const double f = v.glide * (1 + .015 * std::sin(kTwoPi * .7 * t + v.freq));
            v.phase += kTwoPi * f / rate;
            if (v.phase > kTwoPi * 64) v.phase -= kTwoPi * 64;
            // Six harmonics falling as n^-1.3, by the Chebyshev recurrence sin((n + 1) x) = 2 cos x sin(n x) - sin((n - 1) x).
            static constexpr double weight[6] = {1.0, .40613, .23974, .16494, .12341, .09737};
            const double c = std::cos(v.phase);
            double s1 = std::sin(v.phase), s0 = 0, s = 0;
            for (int n = 0; n < 6; ++n) { s += weight[n] * s1; const double s2 = 2 * c * s1 - s0; s0 = s1; s1 = s2; }
            a = float(v.amp * .35 * env * s);
            v.phase2 += kTwoPi * tactile(f) / rate;
            if (v.phase2 > kTwoPi) v.phase2 -= kTwoPi;
            h = float(v.amp * .8 * env * std::sin(v.phase2));
            break;
        }
        case MS_PRECURSOR_CRACKLE: {
            if (v.clicks && v.age >= v.nextClick) {
                --v.clicks;
                const float level = v.amp * float(v.rng.between(.3, 1));
                v.burst = std::uint32_t(.0004 * rate) + 1;
                v.burstAmp = level;
                tap(v, level * .6f, 300, .002);
                v.nextClick = v.age + std::uint32_t(v.rng.exponential() * dur / std::max(1u, v.clicks + 1) * rate) + 1;
            }
            float x = 0;
            if (v.burst) { --v.burst; x = v.burstAmp * v.rng.noise(); }
            const float bright = x - v.hp;  // first difference: a bright click
            v.hp = x;
            a = bright * .5f;
            h = tapSample(v);
            break;
        }
        case MS_PRECURSOR_FIBRE_SNAP: {
            float x = t < .0015 ? v.rng.noise() * float(1 - t / .0015) : 0.f;
            v.phase += kTwoPi * v.freq / rate;
            a = float(v.amp * (.6 * x + .35 * std::exp(-t / .012) * std::sin(v.phase)));
            h = t < .01 ? float(v.amp * std::sin(kPi * t / .01) * std::sin(kTwoPi * 180 * t)) : 0.f;
            break;
        }
        case MS_PRECURSOR_FAILURE: {
            const float n = v.rng.noise();
            v.lp += (n - v.lp) * .35f;
            v.phase += kTwoPi * 55 * (1 + .5 * std::exp(-t / .02)) / rate;
            a = float(v.amp * (.7 * std::exp(-t / .06) * v.lp + .6 * std::exp(-t / .12) * std::sin(v.phase)));
            v.phase2 += kTwoPi * 50 / rate;
            h = float(v.amp * std::min(1.0, t / .002) * std::exp(-t / .12) * std::sin(v.phase2));
            break;
        }
        default: break;
        }
        if (++v.age >= v.length) v.active = false;
    }
};

extern "C" {

ms_status ms_precursor_params_default(ms_precursor_material material, ms_precursor_params* params) {
    if (!params || std::uint32_t(material) >= MS_PRECURSOR_MATERIAL_COUNT) return MS_ERR_INVALID_ARGUMENT;
    const auto& d = kDefaults[material];
    ms_precursor_params p{};
    p.material = material;
    for (std::uint32_t v = 0; v < kWarning; ++v) {
        const auto& r = d.voice[v];
        p.voice[v] = {r.weight, r.onset, r.maxRate, r.slip, r.yield, r.duration};
    }
    p.hold_share = d.hold;
    p.felicity = d.felicity;
    p.rate_reference_per_s = .2f;   // a fifth of the capacity added per second counts as fast
    p.slip_reference_m_s = .01f;    // a centimetre a second at a joint is a loud slip
    p.slip_threshold_m_s = .0005f;
    p.yield_reference_per_s = .05f; // 5 % of the section yielding per second
    p.member_frequency_hz = d.memberHz;
    p.body_frequency_hz = d.bodyHz;
    p.rate_smoothing_ms = 50;
    p.audio_gain = 1;
    p.haptic_gain = 1;
    p.audio_synth_mask = (1u << MS_PRECURSOR_VOICE_COUNT) - 1u;
    p.seed = 0x5EEDu + std::uint32_t(material);
    *params = p;
    return MS_OK;
}

ms_precursor_behaviour ms_precursor_default_behaviour(ms_precursor_material material, int32_t compression) {
    switch (material) {
    case MS_PRECURSOR_TIMBER: return MS_PRECURSOR_SPLINTER;
    case MS_PRECURSOR_STEEL:
    case MS_PRECURSOR_ALUMINIUM: return compression ? MS_PRECURSOR_BUCKLE : MS_PRECURSOR_BEND;
    case MS_PRECURSOR_CONCRETE:
    case MS_PRECURSOR_MASONRY: return compression ? MS_PRECURSOR_CRUMPLE : MS_PRECURSOR_CRACK;
    case MS_PRECURSOR_STEEL_CABLE:
    case MS_PRECURSOR_FIBRE_ROPE:
    case MS_PRECURSOR_CHAIN: return MS_PRECURSOR_SNAP;
    case MS_PRECURSOR_GLASS: return MS_PRECURSOR_SHATTER;
    default: return MS_PRECURSOR_CRACK;
    }
}

const char* ms_precursor_material_name(ms_precursor_material m) {
    static const char* names[] = {"timber", "steel", "aluminium", "concrete", "masonry", "steel_cable", "fibre_rope", "chain", "glass"};
    return std::uint32_t(m) < MS_PRECURSOR_MATERIAL_COUNT ? names[m] : "unknown";
}
const char* ms_precursor_voice_name(ms_precursor_voice v) {
    static const char* names[] = {"creak", "ping", "groan", "crackle", "fibre_snap", "failure"};
    return std::uint32_t(v) < MS_PRECURSOR_VOICE_COUNT ? names[v] : "unknown";
}
const char* ms_precursor_behaviour_name(ms_precursor_behaviour b) {
    static const char* names[] = {"bend", "buckle", "crack", "shatter", "splinter", "tear", "snap", "crumple"};
    return std::uint32_t(b) < MS_PRECURSOR_BEHAVIOUR_COUNT ? names[b] : "unknown";
}

ms_status ms_precursor_expect(const ms_precursor_params* params, const ms_precursor_drive* drive, ms_precursor_expectation* out) {
    if (!params || !drive || !out) return MS_ERR_INVALID_ARGUMENT;
    expect(sanitised(*params), *drive, *out);
    return MS_OK;
}

ms_status ms_precursor_create(float sample_rate, const ms_precursor_params* params, ms_precursor** precursor) {
    if (!precursor || !(sample_rate >= 8000 && sample_rate <= 192000)) return MS_ERR_INVALID_ARGUMENT;
    auto* p = new (std::nothrow) ms_precursor;
    if (!p) return MS_ERR_OUT_OF_MEMORY;
    p->rate = sample_rate;
    ms_precursor_params d;
    ms_precursor_params_default(MS_PRECURSOR_STEEL, &d);
    p->params = sanitised(params ? *params : d);
    p->reseed();
    p->control();
    *precursor = p;
    return MS_OK;
}

void ms_precursor_destroy(ms_precursor* precursor) { delete precursor; }

ms_status ms_precursor_set_params(ms_precursor* p, const ms_precursor_params* params) {
    if (!p || !params) return MS_ERR_INVALID_ARGUMENT;
    p->params = sanitised(*params);
    return MS_OK;
}

ms_status ms_precursor_set_state(ms_precursor* p, const ms_precursor_state* s) {
    if (!p || !s) return MS_ERR_INVALID_ARGUMENT;
    ms_precursor_state next{};
    next.utilisation = std::max(0.f, finite(s->utilisation, 0));
    next.yielded_fraction = clampf(s->yielded_fraction, 0, 1, 0);
    next.slip_speed_m_s = std::max(0.f, finite(s->slip_speed_m_s, 0));
    next.compression = s->compression ? 1 : 0;
    if (p->hasState && p->frames != p->curFrame) {
        p->prevU = p->state.utilisation; p->prevY = p->state.yielded_fraction; p->prevFrame = p->curFrame; p->hasPrev = true;
    }
    p->state = next;
    p->curFrame = p->frames;
    p->hasState = true;
    if (p->hasPrev && p->curFrame > p->prevFrame) {
        const double dt = double(p->curFrame - p->prevFrame) / p->rate;
        // Utilisation over 1 still rises toward failure; the drive clamps it, the rate keeps it.
        p->rawURate = float((std::min(next.utilisation, 2.f) - std::min(p->prevU, 2.f)) / dt);
        p->rawYRate = float((next.yielded_fraction - p->prevY) / dt);
    }
    return MS_OK;
}

ms_status ms_precursor_fail(ms_precursor* p, ms_precursor_behaviour behaviour, float intensity) {
    if (!p || std::uint32_t(behaviour) >= MS_PRECURSOR_BEHAVIOUR_COUNT) return MS_ERR_INVALID_ARGUMENT;
    if (p->failed || p->pendingFail) return MS_OK;
    p->pendingFail = true;
    p->failBehaviour = std::uint8_t(behaviour);
    p->failIntensity = clampf(intensity, 0, 1, 1);
    return MS_OK;
}

ms_status ms_precursor_process(ms_precursor* p, uint32_t frames, float* audio, float* haptic, ms_precursor_event* events, uint32_t capacity,
                               uint32_t* count) {
    if (!p || (capacity && !events)) return MS_ERR_INVALID_ARGUMENT;
    std::uint32_t written = 0;
    const double dt = 1.0 / p->rate;
    const float ag = p->params.audio_gain, hg = p->params.haptic_gain;
    for (std::uint32_t i = 0; i < frames; ++i) {
        if (p->frames % kControlFrames == 0) p->control();
        if (p->pendingFail && i == 0) {
            p->pendingFail = false;
            p->failed = true;
            for (auto& r : p->expectation.rate_hz) r = 0;
            p->spawn(MS_PRECURSOR_FAILURE, 0, events, capacity, written);
        }
        if (!p->failed) {
            for (std::uint32_t v = 0; v < kWarning; ++v) {
                const double r = p->expectation.rate_hz[v];
                if (r <= 0) continue;
                p->integral[v] += r * dt;
                if (p->integral[v] >= p->threshold[v]) {  // time rescaling: unit exponential against the integrated rate
                    p->integral[v] -= p->threshold[v];
                    p->threshold[v] = p->rng.exponential();
                    p->spawn(v, i, events, capacity, written);
                }
            }
        }
        float a = 0, h = 0;
        for (auto& v : p->voices) {
            if (!v.active) continue;
            float va, vh;
            const bool sound = v.sound;
            p->render(v, va, vh);
            if (sound) a += va;
            h += vh;
        }
        if (audio) audio[i] = a * ag;
        if (haptic) haptic[i] = h * hg;
        ++p->frames;
    }
    if (count) *count = written;
    return MS_OK;
}

void ms_precursor_reset(ms_precursor* p) {
    if (!p) return;
    const auto params = p->params;
    const auto rate = p->rate;
    p->~ms_precursor();
    new (p) ms_precursor;
    p->rate = rate;
    p->params = params;
    p->reseed();
    p->control();
}

void ms_precursor_get_status(const ms_precursor* p, ms_precursor_status* s) {
    if (!p || !s) return;
    *s = {};
    s->drive = p->drive;
    s->expectation = p->expectation;
    s->frames = p->frames;
    for (std::uint32_t v = 0; v < MS_PRECURSOR_VOICE_COUNT; ++v) s->events[v] = p->counts[v];
    s->events_dropped = p->dropped;
    s->voices_stolen = p->stolen;
    s->failed = p->failed ? 1 : 0;
}

}  // extern "C"
