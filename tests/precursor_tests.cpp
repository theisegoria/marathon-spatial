// Failure precursor tests. Everything renders to memory; nothing here touches a device.
#include "marathon_spatial/marathon_spatial_precursor.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

constexpr float kRate = 48000.f;
constexpr std::uint32_t kTick = 800;  // 60 Hz simulation ticks at 48 kHz
int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
void within(double actual, double lo, double hi, const char* what) {
    const bool ok = actual >= lo && actual <= hi;
    std::printf("%s %-66s %.5g in [%.5g, %.5g]\n", ok ? "  ok" : "FAIL", what, actual, lo, hi);
    if (!ok) ++failures;
}

ms_precursor_params defaults(ms_precursor_material m) {
    ms_precursor_params p;
    ms_precursor_params_default(m, &p);
    return p;
}
ms_precursor_expectation expectAt(const ms_precursor_params& p, float u, float rise, float y = 0, float yieldRate = 0, float slip = 0, int compression = 0) {
    ms_precursor_drive d{};
    d.utilisation = u;
    d.utilisation_rate_per_s = rise * p.rate_reference_per_s;
    d.yielded_fraction = y;
    d.yield_rate_per_s = yieldRate;
    d.slip_speed_m_s = slip;
    d.compression = compression;
    ms_precursor_expectation e;
    ms_precursor_expect(&p, &d, &e);
    return e;
}
float lowestOnset(const ms_precursor_params& p) {
    float lo = 1;
    for (std::uint32_t v = 0; v < MS_PRECURSOR_WARNING_VOICES; ++v)
        if (p.voice[v].weight > 0 && p.voice[v].max_rate_hz > 0) lo = std::min(lo, p.voice[v].onset);
    return lo;
}

void testNamesAndDefaults() {
    std::printf("names and defaults\n");
    bool ok = true;
    for (std::uint32_t m = 0; m < MS_PRECURSOR_MATERIAL_COUNT; ++m) {
        ms_precursor_params p;
        ok &= ms_precursor_params_default(ms_precursor_material(m), &p) == MS_OK;
        ok &= std::strcmp(ms_precursor_material_name(ms_precursor_material(m)), "unknown") != 0;
        ok &= lowestOnset(p) < 1;
    }
    check(ok, "every material has defaults, a name and at least one voice");
    check(std::strcmp(ms_precursor_voice_name(MS_PRECURSOR_GROAN), "groan") == 0 && std::strcmp(ms_precursor_behaviour_name(MS_PRECURSOR_SNAP), "snap") == 0,
          "voice and behaviour names");
    check(ms_precursor_default_behaviour(MS_PRECURSOR_STEEL, 1) == MS_PRECURSOR_BUCKLE && ms_precursor_default_behaviour(MS_PRECURSOR_CONCRETE, 0) == MS_PRECURSOR_CRACK &&
              ms_precursor_default_behaviour(MS_PRECURSOR_FIBRE_ROPE, 0) == MS_PRECURSOR_SNAP && ms_precursor_default_behaviour(MS_PRECURSOR_TIMBER, 0) == MS_PRECURSOR_SPLINTER,
          "default failure behaviours");
    ms_precursor_params bad;
    check(ms_precursor_params_default(MS_PRECURSOR_MATERIAL_COUNT, &bad) == MS_ERR_INVALID_ARGUMENT, "unknown material refused");
    ms_precursor* x = nullptr;
    check(ms_precursor_create(1000.f, nullptr, &x) == MS_ERR_INVALID_ARGUMENT && !x, "absurd sample rate refused");
}

// Rates and intensities rise monotonically with every input.
void testMonotonic() {
    std::printf("monotonic in utilisation, its rise, damage, its growth and slip\n");
    bool u = true, rise = true, y = true, growth = true, slip = true, urgency = true;
    for (std::uint32_t m = 0; m < MS_PRECURSOR_MATERIAL_COUNT; ++m) {
        const auto p = defaults(ms_precursor_material(m));
        auto prev = expectAt(p, 0, 1);
        for (int i = 1; i <= 130; ++i) {
            const auto e = expectAt(p, i * .01f, 1);
            for (std::uint32_t v = 0; v < MS_PRECURSOR_WARNING_VOICES; ++v) u &= e.rate_hz[v] >= prev.rate_hz[v] && e.intensity[v] >= prev.intensity[v];
            urgency &= e.urgency >= prev.urgency;
            prev = e;
        }
        prev = expectAt(p, .9f, 0);
        for (int i = 1; i <= 60; ++i) {
            const auto e = expectAt(p, .9f, i * .1f);
            for (std::uint32_t v = 0; v < MS_PRECURSOR_WARNING_VOICES; ++v) rise &= e.rate_hz[v] >= prev.rate_hz[v] && e.intensity[v] >= prev.intensity[v];
            prev = e;
        }
        prev = expectAt(p, .6f, 1, 0);
        for (int i = 1; i <= 20; ++i) {
            const auto e = expectAt(p, .6f, 1, i * .05f);
            for (std::uint32_t v = 0; v < MS_PRECURSOR_WARNING_VOICES; ++v) y &= e.rate_hz[v] >= prev.rate_hz[v] && e.intensity[v] >= prev.intensity[v];
            prev = e;
        }
        prev = expectAt(p, .3f, 0, 0, 0);
        for (int i = 1; i <= 40; ++i) {
            const auto e = expectAt(p, .3f, 0, 0, i * .01f);
            for (std::uint32_t v = 0; v < MS_PRECURSOR_WARNING_VOICES; ++v) growth &= e.rate_hz[v] >= prev.rate_hz[v] && e.intensity[v] >= prev.intensity[v];
            prev = e;
        }
        prev = expectAt(p, .3f, 0, 0, 0, 0);
        for (int i = 1; i <= 60; ++i) {
            const auto e = expectAt(p, .3f, 0, 0, 0, i * .001f);
            for (std::uint32_t v = 0; v < MS_PRECURSOR_WARNING_VOICES; ++v) slip &= e.rate_hz[v] >= prev.rate_hz[v] && e.intensity[v] >= prev.intensity[v];
            prev = e;
        }
    }
    check(u, "nondecreasing in utilisation, every material and voice (0 to 1.3)");
    check(urgency, "urgency nondecreasing in utilisation");
    check(rise, "nondecreasing in the load's rise (Kaiser: rising load talks)");
    check(y, "nondecreasing in the yielded share (Felicity: damage lowers the onset)");
    check(growth, "nondecreasing in yield growth");
    check(slip, "nondecreasing in slip speed");
    const auto steel = defaults(MS_PRECURSOR_STEEL);
    const auto lo = expectAt(steel, .8f, 1), hi = expectAt(steel, .99f, 1);
    within(hi.rate_hz[MS_PRECURSOR_PING] / std::max(1e-6f, lo.rate_hz[MS_PRECURSOR_PING]), 4, 1e6, "steel ping rate, 0.99 over 0.8 of capacity");
    const auto still = expectAt(steel, .95f, 0), rising = expectAt(steel, .95f, 1);
    within(still.rate_hz[MS_PRECURSOR_PING] / rising.rate_hz[MS_PRECURSOR_PING], .05, .5, "steel at a held 0.95 load talks less than rising (creep share)");
}

void testThreshold() {
    std::printf("nothing below the threshold\n");
    bool quietExpect = true;
    for (std::uint32_t m = 0; m < MS_PRECURSOR_MATERIAL_COUNT; ++m) {
        const auto p = defaults(ms_precursor_material(m));
        const float onset = lowestOnset(p);
        for (float u = 0; u < onset; u += .01f)
            for (float rise : {0.f, 1.f, 4.f}) {
                const auto e = expectAt(p, u, rise, 0, 0, p.slip_threshold_m_s * .5f);
                for (std::uint32_t v = 0; v < MS_PRECURSOR_WARNING_VOICES; ++v) quietExpect &= e.rate_hz[v] == 0 && e.intensity[v] == 0;
            }
    }
    check(quietExpect, "zero rate and level under every onset, no damage, slip under its threshold");
    // An instance driven just under its onset, rising and falling for 10 s: not one event, not one nonzero sample.
    bool silent = true;
    std::uint32_t events = 0;
    for (std::uint32_t m = 0; m < MS_PRECURSOR_MATERIAL_COUNT; ++m) {
        const auto p = defaults(ms_precursor_material(m));
        ms_precursor* x = nullptr;
        ms_precursor_create(kRate, &p, &x);
        const float top = lowestOnset(p) - .02f;
        std::vector<float> a(kTick), h(kTick);
        ms_precursor_event ev[64];
        for (int t = 0; t < 600; ++t) {
            ms_precursor_state s{};
            s.utilisation = top * float(.5 + .5 * std::sin(t * .05));
            ms_precursor_set_state(x, &s);
            std::uint32_t n = 0;
            ms_precursor_process(x, kTick, a.data(), h.data(), ev, 64, &n);
            events += n;
            for (std::uint32_t i = 0; i < kTick; ++i) silent &= a[i] == 0 && h[i] == 0;
        }
        ms_precursor_destroy(x);
    }
    check(silent && events == 0, "10 s just under the onset, every material: silent, no events");
}

struct Run {
    std::vector<ms_precursor_event> events;  // frame is absolute
    std::vector<float> audio, haptic;
    std::vector<float> groanAtSecond;
};
// A load ramp from nothing to the rated limit over rampSeconds, the yielded share growing ever faster over the last fifth, failure at
// the end, then one more second.
Run ramp(const ms_precursor_params& p, float rampSeconds, std::uint32_t chunk, int compression = 0, bool keepAudio = false) {
    Run run;
    ms_precursor* x = nullptr;
    ms_precursor_create(kRate, &p, &x);
    const std::uint32_t ticks = std::uint32_t(rampSeconds * 60), after = 60;
    std::vector<float> a(kTick), h(kTick);
    std::vector<ms_precursor_event> ev(512);
    for (std::uint32_t t = 0; t <= ticks + after; ++t) {
        if (t <= ticks) {
            const float u = float(t) / float(ticks);
            ms_precursor_state s{};
            s.utilisation = u;
            const float k = std::max(0.f, (u - .8f) / .2f);
            s.yielded_fraction = .3f * k * k;  // yielding spreads faster as the load nears the limit
            s.compression = compression;
            ms_precursor_set_state(x, &s);
        }
        if (t == ticks) ms_precursor_fail(x, ms_precursor_default_behaviour(p.material, compression), 1);
        std::uint32_t done = 0;
        while (done < kTick) {
            const std::uint32_t n = std::min(chunk, kTick - done);
            std::uint32_t count = 0;
            ms_precursor_process(x, n, a.data() + done, h.data() + done, ev.data(), std::uint32_t(ev.size()), &count);
            for (std::uint32_t i = 0; i < count; ++i) {
                auto e = ev[i];
                e.frame += t * kTick + done;
                run.events.push_back(e);
            }
            done += n;
        }
        if (keepAudio) {
            run.audio.insert(run.audio.end(), a.begin(), a.end());
            run.haptic.insert(run.haptic.end(), h.begin(), h.end());
        }
        if (t % 60 == 0) {
            ms_precursor_status st;
            ms_precursor_get_status(x, &st);
            run.groanAtSecond.push_back(st.expectation.groan_hz);
        }
    }
    ms_precursor_destroy(x);
    return run;
}

void testRampToFailure() {
    std::printf("scripted load ramp to failure\n");
    const float seconds = 10;
    for (std::uint32_t m = 0; m < MS_PRECURSOR_MATERIAL_COUNT; ++m) {
        const auto p = defaults(ms_precursor_material(m));
        const auto run = ramp(p, seconds, kTick);
        const float onsetSecond = std::min(lowestOnset(p), .8f) * seconds;  // the ramp starts yielding at 0.8
        std::vector<std::uint32_t> perSecond(12, 0);
        std::vector<double> levelSum(12, 0);
        std::uint64_t failFrame = 0, firstFrame = ~0ull, afterFail = 0;
        std::uint32_t failuresSeen = 0;
        for (const auto& e : run.events) {
            if (e.voice == MS_PRECURSOR_FAILURE) { ++failuresSeen; failFrame = e.frame; continue; }
            if (failuresSeen) { ++afterFail; continue; }
            firstFrame = std::min<std::uint64_t>(firstFrame, e.frame);
            const auto s = std::min<std::size_t>(11, e.frame / std::uint64_t(kRate));
            ++perSecond[s];
            levelSum[s] += e.intensity;
        }
        char line[160];
        const auto name = ms_precursor_material_name(ms_precursor_material(m));
        std::snprintf(line, sizeof line, "%s: one failure event, last, nothing after it", name);
        check(failuresSeen == 1 && afterFail == 0 && !run.events.empty() && run.events.back().voice == MS_PRECURSOR_FAILURE, line);
        std::snprintf(line, sizeof line, "%s: failure at the end of the ramp (s)", name);
        within(double(failFrame) / kRate, seconds, seconds + 1.0 / 60 + 1e-3, line);
        std::snprintf(line, sizeof line, "%s: first precursor no earlier than the onset (s)", name);
        within(double(firstFrame) / kRate, onsetSecond - 1.0 / 60, seconds, line);
        const std::uint32_t last = perSecond[9];
        std::uint32_t earlier = 0;
        for (int s = 0; s < 9; ++s) earlier = std::max(earlier, perSecond[s]);
        std::snprintf(line, sizeof line, "%s: events in the last second (most of any second; %u before)", name, earlier);
        within(last, std::max<std::uint32_t>(3, earlier), 1e6, line);
        // Mean level: the last second against the first second anything sounded.
        int first = 0;
        while (first < 9 && perSecond[first] == 0) ++first;
        if (first < 9 && perSecond[first] >= 2) {
            std::snprintf(line, sizeof line, "%s: mean event level, last second over the first second heard", name);
            within((levelSum[9] / last) / (levelSum[first] / perSecond[first]), 1.0, 100, line);
        }
    }
}

void testGroanFollowsLoad() {
    std::printf("the groan's pitch tells the load\n");
    const auto steel = defaults(MS_PRECURSOR_STEEL);
    const auto strut = ramp(steel, 4, kTick, 1);
    const auto cable = ramp(defaults(MS_PRECURSOR_STEEL_CABLE), 4, kTick, 0);
    bool falls = true, rises = true;
    for (std::size_t i = 1; i + 1 < strut.groanAtSecond.size(); ++i) falls &= strut.groanAtSecond[i] < strut.groanAtSecond[i - 1];
    for (std::size_t i = 2; i + 1 < cable.groanAtSecond.size(); ++i) rises &= cable.groanAtSecond[i] > cable.groanAtSecond[i - 1];
    check(falls, "a strut's mode falls as it nears buckling: f0 sqrt(1 - P / Pcr)");
    check(rises, "a cable's note rises as it tightens: f ~ sqrt(T)");
    within(strut.groanAtSecond[4] / steel.member_frequency_hz, .15, .25, "strut at the limit: at most sqrt(0.04) of its unloaded mode, as clamped");
}

void testDeterminismAndClock() {
    std::printf("one clock: chunking, haptics with sound, the synthesis mask\n");
    const auto p = defaults(MS_PRECURSOR_STEEL);
    const auto a = ramp(p, 6, kTick, 0, true), b = ramp(p, 6, 37, 0, true);
    bool same = a.events.size() == b.events.size() && a.audio == b.audio && a.haptic == b.haptic;
    for (std::size_t i = 0; same && i < a.events.size(); ++i) same &= a.events[i].frame == b.events[i].frame && a.events[i].voice == b.events[i].voice;
    check(same, "bit identical events, audio and haptics whatever the block size");
    // Each ping is felt within 1 ms of its frame, and nothing is felt before the first event.
    std::uint32_t pings = 0, felt = 0;
    for (const auto& e : a.events) {
        if (e.voice != MS_PRECURSOR_PING) continue;
        ++pings;
        bool f = false;
        for (std::uint64_t i = e.frame; i < std::min<std::uint64_t>(a.haptic.size(), e.frame + 48); ++i) f |= std::abs(a.haptic[i]) > 1e-4f;
        felt += f;
    }
    check(pings > 0 && felt == pings, "every ping felt within 1 ms of its event frame");
    const auto first = a.events.empty() ? a.haptic.size() : std::size_t(a.events.front().frame);
    bool quiet = true;
    for (std::size_t i = 0; i < first; ++i) quiet &= a.haptic[i] == 0 && a.audio[i] == 0;
    check(quiet, "nothing heard or felt before the first event");
    // The haptic signal sits in the tactile band, the sound above it: first-difference energy over signal energy is
    // (2 sin(pi f / fs))^2, 0.0154 for 300 Hz and 1.5 for 3 kHz.
    auto brightness = [](const std::vector<float>& x) {
        double e = 0, d = 0;
        for (std::size_t i = 1; i < x.size(); ++i) { e += double(x[i]) * x[i]; d += double(x[i] - x[i - 1]) * (x[i] - x[i - 1]); }
        return e > 0 ? d / e : 0.0;
    };
    within(brightness(a.haptic), 0, .06, "haptic signal: mostly under about 550 Hz (difference energy ratio)");
    within(brightness(a.audio), .06, 4, "audio signal: brighter than the haptic one");
    auto silentP = p;
    silentP.audio_synth_mask = 0;
    const auto c = ramp(silentP, 6, kTick, 0, true);
    bool noAudio = true;
    for (float v : c.audio) noAudio &= v == 0;
    check(noAudio && c.haptic == a.haptic && c.events.size() == a.events.size(), "mask 0: no sound, the same events and haptics (host plays recordings)");
    double peakA = 0, peakH = 0;
    for (float v : a.audio) peakA = std::max(peakA, double(std::abs(v)));
    for (float v : a.haptic) peakH = std::max(peakH, double(std::abs(v)));
    within(peakA, .01, 4, "audio peak");
    within(peakH, .01, 4, "haptic peak");
}

void testFailureAndReset() {
    std::printf("failure ends it; reset starts again\n");
    const auto p = defaults(MS_PRECURSOR_FIBRE_ROPE);
    ms_precursor* x = nullptr;
    ms_precursor_create(kRate, &p, &x);
    ms_precursor_state s{};
    s.utilisation = .98f;
    ms_precursor_set_state(x, &s);
    std::vector<float> a(kTick), h(kTick);
    ms_precursor_event ev[256];
    std::uint32_t n = 0, total = 0;
    ms_precursor_process(x, kTick, a.data(), h.data(), ev, 256, &n);
    s.utilisation = 1.02f;
    ms_precursor_set_state(x, &s);
    for (int t = 0; t < 30; ++t) { ms_precursor_process(x, kTick, a.data(), h.data(), ev, 256, &n); total += n; }
    check(total > 0, "a rope at its rating, still rising: events");
    ms_precursor_fail(x, MS_PRECURSOR_SNAP, .9f);
    ms_precursor_fail(x, MS_PRECURSOR_SNAP, .9f);
    ms_precursor_process(x, kTick, a.data(), h.data(), ev, 256, &n);
    check(n == 1 && ev[0].voice == MS_PRECURSOR_FAILURE && ev[0].frame == 0 && ev[0].behaviour == MS_PRECURSOR_SNAP, "one FAILURE event at the first frame");
    total = 0;
    for (int t = 0; t < 60; ++t) { ms_precursor_process(x, kTick, a.data(), h.data(), ev, 256, &n); total += n; }
    ms_precursor_status st;
    ms_precursor_get_status(x, &st);
    check(total == 0 && st.failed && st.events[MS_PRECURSOR_FAILURE] == 1, "nothing after it");
    ms_precursor_reset(x);
    ms_precursor_set_state(x, &s);
    ms_precursor_process(x, kTick, a.data(), h.data(), ev, 256, &n);
    s.utilisation = 1.05f;
    ms_precursor_set_state(x, &s);
    total = 0;
    for (int t = 0; t < 30; ++t) { ms_precursor_process(x, kTick, a.data(), h.data(), ev, 256, &n); total += n; }
    ms_precursor_get_status(x, &st);
    check(total > 0 && !st.failed, "after reset it talks again");
    ms_precursor_destroy(x);
}

void testSlipAndFelicity() {
    std::printf("slip and damage\n");
    const auto steel = defaults(MS_PRECURSOR_STEEL);
    const auto stuck = expectAt(steel, .2f, 0), sliding = expectAt(steel, .2f, 0, 0, 0, .01f);
    check(stuck.rate_hz[MS_PRECURSOR_PING] == 0 && sliding.rate_hz[MS_PRECURSOR_PING] > 0 && sliding.rate_hz[MS_PRECURSOR_CREAK] > 0,
          "a lightly loaded clamp sliding pings and creaks; stuck, it is silent");
    const auto sound = expectAt(steel, .6f, 1, 0), cracked = expectAt(steel, .6f, 1, .8f);
    check(sound.rate_hz[MS_PRECURSOR_PING] == 0 && cracked.rate_hz[MS_PRECURSOR_PING] > 0, "a damaged element talks below its sound onset (Felicity)");
    const auto concrete = defaults(MS_PRECURSOR_CONCRETE), glass = defaults(MS_PRECURSOR_GLASS);
    check(expectAt(concrete, .5f, 1).rate_hz[MS_PRECURSOR_CRACKLE] > 0 && expectAt(glass, .5f, 1).rate_hz[MS_PRECURSOR_CRACKLE] == 0,
          "concrete warns at half its strength; glass does not");
}

}  // namespace

int main() {
    testNamesAndDefaults();
    testMonotonic();
    testThreshold();
    testRampToFailure();
    testGroanFollowsLoad();
    testDeterminismAndClock();
    testFailureAndReset();
    testSlipAndFelicity();
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
