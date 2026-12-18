// Haptic mix tests: bus graph, ducks, snapshots, cross-modal links, bass handoff, band stage, accessibility.
// Everything is arithmetic in memory; nothing here touches a device.
#include "marathon_spatial/marathon_spatial_haptic_mix.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
constexpr double kTwoPi = 6.283185307179586;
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
ms_haptic_mix_state step(ms_haptic_mix* m, float seconds, float dt = .001f) {
    ms_haptic_mix_state s{};
    for (float t = 0; t < seconds - 1e-6f; t += dt) ms_haptic_mix_update(m, dt, &s);
    return s;
}
std::vector<float> stereo_tone(double hz, double rate, std::size_t frames, double amplitude = .5) {
    std::vector<float> x(frames * 2);
    for (std::size_t n = 0; n < frames; ++n) x[2 * n] = x[2 * n + 1] = float(amplitude * std::sin(kTwoPi * hz * n / rate));
    return x;
}
double peak_after(const std::vector<float>& x, std::size_t from_frame, int ch = 0) {
    double p = 0;
    for (std::size_t n = from_frame; n < x.size() / 2; ++n) p = std::max(p, std::fabs(double(x[2 * n + ch])));
    return p;
}
double db(double x) { return 20 * std::log10(std::max(x, 1e-12)); }
}  // namespace

int main() {
    std::puts("graph");
    ms_haptic_mix_graph g;
    ms_haptic_mix_graph_default(&g);
    check(ms_haptic_mix_graph_validate(&g) == MS_OK, "the default graph is valid");
    check(g.bus_count == MS_HAPTIC_DEFAULT_BUS_COUNT, "six default buses");
    ms_haptic_mix* m = nullptr;
    check(ms_haptic_mix_create(&g, &m) == MS_OK && m, "create");
    check(ms_haptic_mix_find_bus(m, "ambience") == MS_HAPTIC_BUS_AMBIENCE && ms_haptic_mix_find_bus(m, "nope") == -1, "buses by name");
    {
        ms_haptic_mix_graph bad = g;
        bad.ducks[0].depth_db = 3;
        check(ms_haptic_mix_graph_validate(&bad) != MS_OK, "a positive duck depth is refused");
        bad = g;
        bad.ducks[0].targets = 1u << 9;
        check(ms_haptic_mix_graph_validate(&bad) != MS_OK, "a target past the buses is refused");
    }
    ms_haptic_mix_state s = step(m, .01f);
    within(s.bus_gain[MS_HAPTIC_BUS_AMBIENCE], .99999, 1.00001, "at rest every bus is at unity");

    std::puts("duck depth and timing (cue ducks ambience: -9 dB, attack 5 ms, hold 60 ms, release 250 ms)");
    ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_CUES, 0);
    s = step(m, .002f);
    within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -3.7, -3.5, "2 ms into the attack, dB");
    s = step(m, .003f);
    within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -9.001, -8.999, "fully engaged after 5 ms, dB");
    within(s.duck_db[MS_HAPTIC_BUS_CONTACTS], -4.001, -3.999, "contacts -4 dB");
    within(s.duck_db[MS_HAPTIC_BUS_CUES], -0.0001, 0.0001, "the cue bus is not ducked by itself");
    within(db(s.bus_gain[MS_HAPTIC_BUS_AMBIENCE]), -9.01, -8.99, "ambience gain follows, dB");
    ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_CUES, MS_HAPTIC_MIX_SILENT_DB);
    s = step(m, .05f);
    within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -9.001, -8.999, "held 50 ms after the cue stops, dB");
    s = step(m, .010f + .125f);
    within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -4.8, -4.2, "half released 125 ms after the hold, dB");
    s = step(m, .13f);
    within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -0.0001, 0.0001, "fully released, dB");
    ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_CUES, -50);
    s = step(m, .02f);
    within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -0.0001, 0.0001, "a cue under the -40 dB threshold ducks nothing");
    ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_CUES, 0);
    ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_WEAPONS, 0);
    s = step(m, .02f);
    within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -9.001, -8.999, "overlapping ducks take the deepest");
    ms_haptic_mix_reset(m);
    {
        ms_haptic_mix_graph muted = g;
        muted.buses[MS_HAPTIC_BUS_CUES].muted = 1;
        ms_haptic_mix_set_graph(m, &muted);
        ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_CUES, 0);
        s = step(m, .02f);
        within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -0.0001, 0.0001, "a muted bus ducks nothing");
        check(s.bus_gain[MS_HAPTIC_BUS_CUES] == 0, "a muted bus is silent");
    }

    std::puts("priority duck");
    {
        ms_haptic_mix_graph p = g;
        p.duck_count = 0;
        p.priority_duck_db = -3;
        ms_haptic_mix_set_graph(m, &p);
        ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_WEAPONS, -10);
        s = step(m, .02f);
        within(s.duck_db[MS_HAPTIC_BUS_IMPACTS], -3.001, -2.999, "weapons (200) duck impacts (180), dB");
        within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -3.001, -2.999, "and ambience (40), dB");
        within(s.duck_db[MS_HAPTIC_BUS_CUES], -0.0001, 0.0001, "but not cues (250)");
        within(s.duck_db[MS_HAPTIC_BUS_WEAPONS], -0.0001, 0.0001, "nor themselves");
    }

    std::puts("snapshots");
    {
        ms_haptic_mix_graph p = g;
        p.snapshot_count = 2;
        std::strcpy(p.snapshots[0].name, "menu");
        p.snapshots[0].bus_offset_db[MS_HAPTIC_BUS_AMBIENCE] = -12;
        p.snapshots[0].fade_in_s = .2f;
        p.snapshots[0].fade_out_s = .4f;
        std::strcpy(p.snapshots[1].name, "low_health");
        p.snapshots[1].bus_offset_db[MS_HAPTIC_BUS_AMBIENCE] = -6;
        p.snapshots[1].bus_offset_db[MS_HAPTIC_BUS_CUES] = 3;
        p.snapshots[1].fade_in_s = 0;
        check(ms_haptic_mix_set_graph(m, &p) == MS_OK, "graph with snapshots");
        const uint32_t menu = uint32_t(ms_haptic_mix_find_snapshot(m, "menu")), low = uint32_t(ms_haptic_mix_find_snapshot(m, "low_health"));
        check(menu == 0 && low == 1, "snapshots by name");
        ms_haptic_mix_activate(m, menu, 1);
        s = step(m, .1f);
        within(s.snapshot_weight[menu], .49, .51, "half way through a 200 ms fade in");
        within(s.snapshot_db[MS_HAPTIC_BUS_AMBIENCE], -6.1, -5.9, "offset interpolates with the weight, dB");
        s = step(m, .1f);
        within(s.snapshot_db[MS_HAPTIC_BUS_AMBIENCE], -12.001, -11.999, "full offset when faded in, dB");
        ms_haptic_mix_activate(m, low, 1);
        s = step(m, .001f);
        within(s.snapshot_db[MS_HAPTIC_BUS_AMBIENCE], -18.001, -17.999, "active snapshots stack, dB");
        within(s.bus_db[MS_HAPTIC_BUS_CUES], 2.999, 3.001, "a snapshot can lift a bus, dB");
        ms_haptic_mix_activate(m, menu, 0);
        s = step(m, .2f);
        within(s.snapshot_db[MS_HAPTIC_BUS_AMBIENCE], -12.1, -11.9, "half way through a 400 ms fade out, dB");
        ms_haptic_mix_set_snapshot_weight(m, menu, .25f);
        s = step(m, .001f);
        within(s.snapshot_weight[menu], .2499, .2501, "follow mode takes the host's weight at once");
        s = step(m, .3f);
        within(s.snapshot_weight[menu], .2499, .2501, "and holds it with no fade of its own");
        ms_haptic_mix_activate(m, menu, 1);
        s = step(m, .05f);
        within(s.snapshot_weight[menu], .49, .51, "activate hands it back to its fades, from where the host left it");
    }

    std::puts("cross-modal links");
    {
        ms_haptic_mix_graph p = g;
        ms_haptic_duck_rule& r = p.ducks[p.duck_count++];
        r = {MS_HAPTIC_SIDECHAIN_EXTERNAL, 5, 1u << MS_HAPTIC_BUS_AMBIENCE, -50, -6, .08f, 0, .6f};  // "dialogue ducks haptic ambience"
        ms_haptic_mix_set_graph(m, &p);
        ms_haptic_mix_set_external_activity(m, 5, -30);
        s = step(m, .04f);
        within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -3.1, -2.9, "an external level half way through its 80 ms attack, dB");
        s = step(m, .04f);
        within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -6.001, -5.999, "external duck fully engaged, dB");
        within(s.duck_db[MS_HAPTIC_BUS_CONTACTS], -0.0001, 0.0001, "and only on its targets");
        ms_haptic_mix_set_external_activity(m, 5, -60);
        s = step(m, .3f);
        within(s.duck_db[MS_HAPTIC_BUS_AMBIENCE], -3.1, -2.9, "half released after 300 ms of a 600 ms release, dB");
        check(s.report_db[0] == MS_HAPTIC_MIX_SILENT_DB, "nothing reported while the cue buses are quiet");
        ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_IMPACTS, -6);
        ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_WEAPONS, -9);
        s = step(m, .001f);
        within(s.report_db[0], -6.001, -5.999, "a big haptic moment is reported at the loudest linked bus, dB");
        ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_IMPACTS, -20);
        ms_haptic_mix_set_bus_activity(m, MS_HAPTIC_BUS_WEAPONS, -20);
        s = step(m, .001f);
        check(s.report_db[0] == MS_HAPTIC_MIX_SILENT_DB, "under the -12 dB link threshold nothing is reported");
    }
    {
        ms_haptic_mix* a = nullptr;
        ms_haptic_mix* b = nullptr;
        ms_haptic_mix_create(&g, &a);
        ms_haptic_mix_create(&g, &b);
        ms_haptic_mix_state sa{}, sb{};
        for (int i = 0; i < 500; ++i) {
            const float level = (i / 37) % 2 ? 0.f : -80.f;
            ms_haptic_mix_set_bus_activity(a, MS_HAPTIC_BUS_CUES, level);
            ms_haptic_mix_set_bus_activity(b, MS_HAPTIC_BUS_CUES, level);
            ms_haptic_mix_update(a, .0107f, &sa);
            ms_haptic_mix_update(b, .0107f, &sb);
        }
        check(std::memcmp(&sa, &sb, sizeof sa) == 0, "identical call sequences give identical states");
        ms_haptic_mix_destroy(a);
        ms_haptic_mix_destroy(b);
    }
    ms_haptic_mix_destroy(m);

    std::puts("bass handoff policies");
    ms_haptic_band_gains bg{};
    ms_haptic_output_desc out{};
    out.kind = MS_HAPTIC_OUTPUT_HEADPHONES;
    check(ms_haptic_bass_handoff(&out, nullptr, &bg) == MS_OK, "headphones");
    within(bg.low_gain, .9999, 1.0001, "headphones: the grips carry the felt bass, low gain");
    within(bg.split_hz, 119.9, 120.1, "headphones: split at the felt band's top, Hz");
    within(bg.missing_share, .9999, 1.0001, "headphones: none of the felt band reaches the body");
    const float headphone_low = bg.low_gain;
    out = {};
    out.kind = MS_HAPTIC_OUTPUT_STEREO_SPEAKERS;
    out.built_in = 1;
    ms_haptic_bass_handoff(&out, nullptr, &bg);
    within(bg.low_gain, .9999, 1.0001, "2.0 built-in (assumed 160 Hz): the grips extend all of it");
    within(bg.split_hz, 159.9, 160.1, "2.0 built-in: split at the speakers' cut-off, Hz");
    check(bg.cutoff_source == MS_HAPTIC_CUTOFF_ASSUMED, "2.0 built-in: cut-off assumed");
    out.built_in = 0;
    ms_haptic_bass_handoff(&out, nullptr, &bg);
    within(bg.low_gain, .85, .86, "2.0 desk (assumed 90 Hz): low gain 0.3 + 0.7 x 0.79");
    out.virtual_bass_cutoff_hz = 160;
    ms_haptic_bass_handoff(&out, nullptr, &bg);
    check(bg.cutoff_source == MS_HAPTIC_CUTOFF_VIRTUAL_BASS && std::fabs(bg.speaker_cutoff_hz - 160) < .01f, "virtual bass's cut-off is used when on");
    out.measured_cutoff_hz = 50;
    ms_haptic_bass_handoff(&out, nullptr, &bg);
    check(bg.cutoff_source == MS_HAPTIC_CUTOFF_MEASURED, "a measured cut-off wins over virtual bass");
    within(bg.low_gain, .55, .57, "2.0 measured 50 Hz: low gain 0.3 + 0.7 x 0.37");
    within(bg.split_hz, 59.9, 60.1, "split clamped to 60 Hz");
    const float stereo_low = bg.low_gain;
    out = {};
    out.kind = MS_HAPTIC_OUTPUT_SPEAKERS_WITH_SUB;
    out.sub_crossover_hz = 80;
    ms_haptic_bass_handoff(&out, nullptr, &bg);
    within(bg.low_gain, .2999, .3001, "2.1: the sub carries the bass, the grips give way to the floor");
    within(bg.high_gain, .9999, 1.0001, "2.1: texture and impacts stay");
    within(bg.split_hz, 79.9, 80.1, "2.1: split at the crossover, Hz");
    check(headphone_low > stereo_low && stereo_low > bg.low_gain, "headphones > 2.0 > 2.1 in the grips' low band");
    out = {};
    ms_haptic_bass_handoff(&out, nullptr, &bg);
    check(bg.low_gain == 1 && bg.high_gain == 1, "unknown output: unity");
    out.kind = 9;
    check(ms_haptic_bass_handoff(&out, nullptr, &bg) != MS_OK, "an invalid kind is refused");

    std::puts("cut-off from a calibration");
    {
        static ms_speaker_cal_result cal{};
        cal.channels = 2;
        for (uint32_t i = 0; i < MS_SPEAKER_CAL_GRID; ++i) {
            const double f = 20 * std::pow(2.0, i / 12.0);
            cal.grid_hz[i] = float(f);
            const double level = -10 * std::log10(1 + std::pow(70 / f, 4));  // 2nd-order high-pass at 70 Hz
            cal.system_db[0][i] = float(level);
            cal.system_db[1][i] = float(level - .2);
        }
        float hz = 0;
        check(ms_haptic_speaker_low_cutoff(&cal, 6, &hz) == MS_OK, "found");
        within(hz, 51, 56, "-6 dB point of a 70 Hz 2nd-order high-pass (53 Hz), Hz");
        cal.channels = 1;
        check(ms_haptic_speaker_low_cutoff(&cal, 6, &hz) == MS_ERR_NOT_FOUND, "no mains, no cut-off");
    }

    std::puts("band stage");
    {
        const double rate = 3000;
        ms_haptic_band_gains sub{80, .3f, 1, 25, 0, MS_HAPTIC_CUTOFF_SUBWOOFER}, unity{80, 1, 1, 0, 0, MS_HAPTIC_CUTOFF_NONE};
        auto run = [&](const ms_haptic_band_gains& gains, double hz) {
            ms_haptic_bands* b = nullptr;
            ms_haptic_bands_create(float(rate), &gains, 0, &b);
            auto x = stereo_tone(hz, rate, 6000);
            for (std::size_t at = 0; at < 6000; at += 32) ms_haptic_bands_process(b, x.data() + 2 * at, uint32_t(std::min<std::size_t>(32, 6000 - at)));
            ms_haptic_bands_destroy(b);
            return peak_after(x, 3000) / .5;
        };
        within(db(run(unity, 40)), -.05, .05, "equal gains keep the magnitude flat at 40 Hz, dB");
        within(db(run(unity, 160)), -.05, .05, "and at 160 Hz, dB");
        within(db(run(sub, 30)), -11, -9.5, "2.1 gains: 30 Hz goes to the floor (0.3), dB");
        within(db(run(sub, 400)), -.3, .1, "2.1 gains: 400 Hz texture untouched, dB");
        ms_haptic_bands* b = nullptr;
        ms_haptic_bands_create(float(rate), &unity, 0, &b);
        check(ms_haptic_bands_active(b) == 0, "unity at rest is inactive");
        ms_haptic_bands_set(b, &sub);
        check(ms_haptic_bands_active(b) != 0, "ramping is active");
        ms_haptic_bands_destroy(b);

        // A route change while a 60 Hz rumble plays: no step larger than the signal's own sample-to-sample movement.
        for (double r : {3000.0, 48000.0}) {
            ms_haptic_band_gains hp{120, 1, 1, 0, 1, MS_HAPTIC_CUTOFF_NONE};
            ms_haptic_bands* c = nullptr;
            ms_haptic_bands_create(float(r), &hp, 0, &c);
            const std::size_t frames = std::size_t(r * .4);
            auto x = stereo_tone(60, r, frames, .6);
            std::vector<float> steady = x;
            const uint32_t block = r > 10000 ? 512 : 32;
            double worst_change = 0, worst_steady = 0;
            for (std::size_t at = 0; at < frames; at += block) {
                if (at >= frames / 2 && at < frames / 2 + block) ms_haptic_bands_set(c, &sub);
                ms_haptic_bands_process(c, x.data() + 2 * at, uint32_t(std::min<std::size_t>(block, frames - at)));
            }
            for (std::size_t n = 2; n < frames; ++n) {
                const double d2 = std::fabs(x[2 * n] - 2 * x[2 * n - 2] + x[2 * n - 4]);
                const double s2 = std::fabs(steady[2 * n] - 2 * steady[2 * n - 2] + steady[2 * n - 4]);
                if (n > frames / 2 - 4 && n < frames / 2 + std::size_t(r * .06)) worst_change = std::max(worst_change, d2);
                worst_steady = std::max(worst_steady, s2);
            }
            within(worst_change / worst_steady, 0, 1.05, r > 10000 ? "48 kHz: no click at a route change (2nd difference ratio)"
                                                                    : "3 kHz: no click at a route change (2nd difference ratio)");
            ms_haptic_bands_destroy(c);
        }
    }

    std::puts("accessibility");
    {
        std::vector<float> x{1, 0, .2f, .6f};
        ms_haptic_mono_fold(x.data(), 2, 1);
        check(x[0] == .5f && x[1] == .5f && std::fabs(x[2] - .4f) < 1e-6f && std::fabs(x[3] - .4f) < 1e-6f, "full mono: both grips at the mean");
        std::vector<float> y{1, 0};
        ms_haptic_mono_fold(y.data(), 1, 0);
        check(y[0] == 1 && y[1] == 0, "amount 0 leaves the stream");

        ms_haptic_direction_cue c{};
        ms_haptic_direction_cue_for({1, 0, 0}, 1, nullptr, &c);
        check(c.right == 1 && c.left < .07f && c.pulses == 1, "a threat to the right: right grip, one pulse");
        ms_haptic_direction_cue_for({-1, 0, -.2f}, 0, nullptr, &c);
        check(c.left == 1 && c.right < .2f, "front left: left grip");
        within(c.level, .349, .351, "urgency 0 is the quiet level");
        ms_haptic_direction_cue_for({0, 0, 1}, .5f, nullptr, &c);
        check(c.pulses == 2 && std::fabs(c.left - c.right) < 1e-5f, "straight behind: a double pulse on both grips");
        within(c.frequency_hz, 79.9, 80.1, "behind is dull (80 Hz)");
        ms_haptic_direction_params mono;
        ms_haptic_direction_params_default(&mono);
        mono.mono = 1;
        ms_haptic_direction_cue_for({1, 0, 0}, 1, &mono, &c);
        check(c.left == 1 && c.right == 1 && c.pulses == 2, "mono: equal grips, a side told by two pulses");
        ms_haptic_direction_cue_for({.1f, 0, 1}, 1, &mono, &c);
        check(c.pulses == 3, "mono: behind told by three pulses");

        ms_haptic_direction_cue_for({1, 0, .6f}, 1, nullptr, &c);  // right and behind: two pulses, right grip
        const float rate = 48000;
        const uint32_t frames = ms_haptic_direction_cue_frames(&c, rate);
        within(frames, 2 * .045 * rate + .07 * rate - 2, 2 * .045 * rate + .07 * rate + 2, "cue length, frames");
        std::vector<float> buf(std::size_t(frames + 100) * 2, 0.f);
        ms_haptic_direction_cue_render(&c, rate, buf.data(), frames + 100);
        double el = 0, er = 0;
        int bursts = 0;
        bool in = false;
        int quiet = 0;
        for (uint32_t n = 0; n < frames + 100; ++n) {
            el += double(buf[2 * n]) * buf[2 * n];
            er += double(buf[2 * n + 1]) * buf[2 * n + 1];
            const bool loud = std::fabs(buf[2 * n + 1]) > .02f;
            if (loud) {
                if (!in) ++bursts;
                in = true;
                quiet = 0;
            } else if (in && ++quiet > 200) in = false;
        }
        check(bursts == 2, "the rendered cue has two bursts");
        check(er > 20 * el, "the rendered cue sits in the right grip");
    }

    std::printf("%s\n", failures ? "haptic mix tests FAILED" : "haptic mix tests passed");
    return failures ? 1 : 0;
}
