// Contact haptics tests. Everything renders to memory; nothing here touches a device.
#include "marathon_spatial/marathon_spatial_contact_haptics.h"
// Included together on purpose: a host includes both, so their names must not collide (ms_contact_kind is physics's).
#include "marathon_spatial/marathon_spatial_physics.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <vector>

// Allocation counter for the no-allocation checks.
static std::atomic<unsigned long long> gAllocations{0};
void* operator new(std::size_t n) {
    ++gAllocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t n) {
    ++gAllocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { ++gAllocations; return std::malloc(n ? n : 1); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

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

struct Synth {
    ms_contact_haptics* h{};
    float rate{};
    explicit Synth(float r, const ms_contact_haptics_config* c = nullptr) : rate(r) {
        if (ms_contact_haptics_create(r, c, &h) != MS_OK) { std::printf("FAIL create\n"); std::exit(1); }
    }
    ~Synth() { ms_contact_haptics_destroy(h); }
    std::vector<float> render(std::uint32_t frames, std::uint32_t block = 512, std::vector<float>* right = nullptr) {
        std::vector<float> l(frames), r(frames);
        for (std::uint32_t at = 0; at < frames; at += block) {
            const std::uint32_t n = std::min(block, frames - at);
            ms_contact_haptics_render(h, n, l.data() + at, r.data() + at);
        }
        if (right) *right = r;
        return l;
    }
};

ms_contact_pair_params row(float hz, float ms, float hardness) {
    ms_contact_pair_params p;
    ms_contact_pair_params_default(&p);
    p.transient_hz = hz;
    p.transient_ms = ms;
    p.hardness = hardness;
    return p;
}

double peak(const std::vector<float>& x, std::size_t from = 0, std::size_t to = SIZE_MAX) {
    double m = 0;
    for (std::size_t i = from; i < std::min(to, x.size()); ++i) m = std::max(m, double(std::abs(x[i])));
    return m;
}
double zeroCrossingHz(const std::vector<float>& x, double rate, std::size_t frames) {
    std::size_t z = 0;
    const std::size_t n = std::min(frames, x.size());
    for (std::size_t i = 1; i < n; ++i)
        if ((x[i - 1] <= 0) != (x[i] <= 0)) ++z;
    return z * rate / (2.0 * n);
}
// Seconds until the envelope stays under peak / 10 (-20 dB).
double decaySeconds(const std::vector<float>& x, double rate) {
    const double p = peak(x);
    std::size_t last = 0;
    for (std::size_t i = 0; i < x.size(); ++i)
        if (std::abs(x[i]) > p * 0.1) last = i;
    return last / rate;
}
// Fundamental by normalised autocorrelation over lags for 20-600 Hz.
double fundamentalHz(const std::vector<float>& x, double rate, std::size_t from) {
    const std::size_t n = x.size() - from;
    const std::size_t minLag = std::size_t(rate / 600), maxLag = std::size_t(rate / 20);
    double best = -1;
    std::size_t bestLag = 0;
    for (std::size_t lag = minLag; lag <= maxLag && lag < n / 2; ++lag) {
        double s = 0, e0 = 0, e1 = 0;
        for (std::size_t i = from; i + lag < x.size(); ++i) { s += x[i] * x[i + lag]; e0 += x[i] * x[i]; e1 += x[i + lag] * x[i + lag]; }
        const double r = s / std::sqrt(e0 * e1 + 1e-30);
        if (r > best + 1e-9) { best = r; bestLag = lag; }
        if (best > 0.9 && r < best - 0.2) break;  // first strong peak
    }
    return bestLag ? rate / bestLag : 0;
}

void weightingTests() {
    std::printf("Equal felt intensity\n");
    within(ms_contact_haptics_threshold_db(250), -1e-6, 1e-6, "threshold at 250 Hz is the reference");
    within(ms_contact_haptics_threshold_db(40), 31.72, 31.74, "threshold at 40 Hz (12 dB per doubling)");
    within(ms_contact_haptics_threshold_db(125), 11.99, 12.01, "threshold at 125 Hz");
    // Interpolation in log frequency between table rows: halfway in log between 100 and 125.
    within(ms_contact_haptics_threshold_db(float(std::sqrt(100.0 * 125.0))), 13.92, 13.94, "log-frequency interpolation");
    within(ms_contact_haptics_threshold_db(5), 35, 35, "held flat below the table");

    ms_contact_haptics_config c;
    ms_contact_haptics_config_default(&c);
    c.domain = MS_CONTACT_DRIVE_DISPLACEMENT;
    c.max_boost_db = 40;
    Synth s(48000, &c);
    const float freqs[] = {25, 40, 63, 100, 160, 250, 320, 400};
    double worst = 0;
    for (float f : freqs) {
        const double expect = std::pow(10.0, ms_contact_haptics_threshold_db(f) / 20.0);
        worst = std::max(worst, std::abs(20 * std::log10(ms_contact_haptics_equal_felt_gain(s.h, f) / expect)));
    }
    within(worst, 0, 1e-4, "displacement gain follows the curve (worst dB error)");
    ms_contact_haptics_config ca;
    ms_contact_haptics_config_default(&ca);
    ca.max_boost_db = 40;
    Synth sa(48000, &ca);
    worst = 0;
    for (float f : freqs) {
        const double db = ms_contact_haptics_threshold_db(f) + 40 * std::log10(f / 250.0);
        worst = std::max(worst, std::abs(20 * std::log10(ms_contact_haptics_equal_felt_gain(sa.h, f)) - db));
    }
    within(worst, 0, 1e-3, "acceleration gain = curve + 40 log10(f / 250) (worst dB error)");
    within(20 * std::log10(ms_contact_haptics_equal_felt_gain(sa.h, 250)), -1e-6, 1e-6, "acceleration gain at 250 Hz is 0 dB");
    Synth boostCap(48000);  // default 12 dB cap
    within(20 * std::log10(ms_contact_haptics_equal_felt_gain(boostCap.h, 1000)), 11.99, 12.01, "boost limit holds");

    // A 40 Hz and a 250 Hz body mode of the same intended strength: rendered levels differ by exactly the curve, so both sit
    // the same distance above threshold.
    auto modeLevel = [&](float hz) {
        ms_contact_pair_params p = row(120, 12, .5f);
        p.impact_gain = 0;
        p.body_gain = 1;
        p.body_decay_scale = 1;
        ms_contact_haptics_set_row(s.h, "generic", &p);
        ms_contact_haptics_reset(s.h);
        ms_contact_impact im{};
        im.row = 0; im.impulse_ns = 0.5f; im.gain = 1; im.mode_count = 1;
        im.mode_hz[0] = hz; im.mode_amplitude[0] = 1; im.mode_decay_seconds[0] = 1.0f;
        ms_contact_haptics_impact(s.h, &im);
        return peak(s.render(9600));
    };
    const double l40 = modeLevel(40), l250 = modeLevel(250);
    const double sl40 = 20 * std::log10(l40) - ms_contact_haptics_threshold_db(40), sl250 = 20 * std::log10(l250) - ms_contact_haptics_threshold_db(250);
    within(sl40 - sl250, -0.3, 0.3, "40 Hz and 250 Hz modes: same dB above threshold");
}

void transientTests() {
    std::printf("Impacts\n");
    Synth s(48000);
    ms_contact_pair_params soft = row(60, 25, .15f), hard = row(380, 3, .95f);
    soft.body_gain = hard.body_gain = 0;
    ms_contact_haptics_set_row(s.h, "rubber", &soft);
    ms_contact_haptics_set_row(s.h, "ceramic", &hard);
    const int32_t rs = ms_contact_haptics_resolve(s.h, "rubber", "rubber", nullptr), rh = ms_contact_haptics_resolve(s.h, "ceramic", "ceramic", nullptr);
    auto hit = [&](int32_t r, float impulse, float contact) {
        ms_contact_haptics_reset(s.h);
        ms_contact_impact im{};
        im.row = r; im.impulse_ns = impulse; im.gain = 1; im.contact_seconds = contact;
        ms_contact_haptics_impact(s.h, &im);
        return s.render(24000);
    };
    const auto a = hit(rs, .5f, 0), b = hit(rh, .5f, 0);
    const double fa = zeroCrossingHz(a, 48000, 1200), fb = zeroCrossingHz(b, 48000, 1200);
    std::printf("     soft %.0f Hz %.1f ms, hard %.0f Hz %.1f ms\n", fa, decaySeconds(a, 48000) * 1e3, fb, decaySeconds(b, 48000) * 1e3);
    check(fb > 2.5 * fa, "harder pair: brighter transient (table pitch)");
    check(decaySeconds(b, 48000) < 0.5 * decaySeconds(a, 48000), "harder pair: shorter transient (table decay)");
    // With Hertz contact times: a stiff pair's short contact is brighter and shorter than a soft pair's long one.
    const auto c = hit(0, .5f, 5e-3f), d = hit(0, .5f, 0.4e-3f);
    check(zeroCrossingHz(d, 48000, 600) > 3 * zeroCrossingHz(c, 48000, 600), "short contact time: brighter");
    check(decaySeconds(d, 48000) < decaySeconds(c, 48000), "short contact time: shorter");
    // A harder hit on the same pair (no contact time): brighter by (J / Jref)^0.2.
    const auto e = hit(0, .1f, 0), f = hit(0, 2.5f, 0);
    within(zeroCrossingHz(f, 48000, 2400) / zeroCrossingHz(e, 48000, 2400), 1.75, 2.05, "harder hit: pitch ratio 25^0.2 = 1.90");
    check(peak(f) > peak(e), "harder hit: stronger");

    // Body modes above the touch band are dropped and counted.
    ms_contact_haptics_meter m0, m1;
    ms_contact_haptics_get_meter(s.h, &m0);
    ms_contact_impact im{};
    im.row = 0; im.impulse_ns = 1; im.gain = 1; im.mode_count = 2;
    im.mode_hz[0] = 180; im.mode_amplitude[0] = 1; im.mode_decay_seconds[0] = .2f;
    im.mode_hz[1] = 1800; im.mode_amplitude[1] = 1; im.mode_decay_seconds[1] = .2f;
    ms_contact_haptics_impact(s.h, &im);
    ms_contact_haptics_get_meter(s.h, &m1);
    check(m1.modes_dropped == m0.modes_dropped + 1, "mode above 500 Hz dropped and counted");

    // 3 kHz report-rate path: the same hit renders with the same level and length.
    Synth r3(3000);
    auto hit3 = [&](Synth& z) {
        ms_contact_impact x{};
        x.row = 0; x.impulse_ns = .5f; x.gain = 1; x.mode_count = 1;
        x.mode_hz[0] = 90; x.mode_amplitude[0] = 1; x.mode_decay_seconds[0] = .08f;
        ms_contact_haptics_impact(z.h, &x);
        return z.render(std::uint32_t(z.rate * 0.5f), 32);
    };
    Synth r48(48000);
    const auto h3 = hit3(r3), h48 = hit3(r48);
    within(20 * std::log10(peak(h3) / peak(h48)), -1.0, 1.0, "3 kHz and 48 kHz peaks agree (dB)");
    within(decaySeconds(h3, 3000) / decaySeconds(h48, 48000), 0.9, 1.1, "3 kHz and 48 kHz decays agree");
    bool ok = true;
    for (float v : h3) ok = ok && std::isfinite(v) && std::abs(v) < 2;
    check(ok, "3 kHz output finite and bounded");
}

void continuousTests() {
    std::printf("Scrape and roll\n");
    Synth s(48000);
    ms_contact_pair_params p;
    ms_contact_pair_params_default(&p);
    p.scrape_irregularity = 0;
    p.scrape_grain_m = .01f;
    p.roll_ripple_m = .02f;
    p.roll_out_of_round = 0;
    ms_contact_haptics_set_row(s.h, "generic", &p);
    auto scrape = [&](float speed) {
        ms_contact_haptics_reset(s.h);
        ms_contact_continuous c{};
        c.row = 0; c.normal_force_n = 20; c.slip_speed = speed; c.gain = 1;
        ms_contact_haptics_contact(s.h, 7, &c);
        std::vector<float> out;
        for (int i = 0; i < 10; ++i) {  // refreshed every 10 ms like a host would
            ms_contact_haptics_contact(s.h, 7, &c);
            const auto block = s.render(480);
            out.insert(out.end(), block.begin(), block.end());
        }
        return out;
    };
    const double f1 = fundamentalHz(scrape(1.f), 48000, 2400), f2 = fundamentalHz(scrape(2.f), 48000, 2400), f3 = fundamentalHz(scrape(.5f), 48000, 2400);
    within(f1, 95, 105, "slip 1 m/s over a 10 mm grain: 100 Hz stick-slip");
    within(f2, 190, 210, "slip 2 m/s: 200 Hz");
    within(f3, 47.5, 52.5, "slip 0.5 m/s: 50 Hz");
    // Irregular surface: no strong periodicity, still felt.
    p.scrape_irregularity = 1;
    ms_contact_haptics_set_row(s.h, "generic", &p);
    const auto irregular = scrape(1.f);
    check(peak(irregular, 2400) > 0.01, "irregular scrape still felt");

    ms_contact_haptics_reset(s.h);
    ms_contact_continuous r{};
    r.row = 0; r.normal_force_n = 20; r.rolling_speed = 2; r.gain = 1;
    std::vector<float> roll;
    for (int i = 0; i < 10; ++i) {
        ms_contact_haptics_contact(s.h, 9, &r);
        const auto block = s.render(480);
        roll.insert(roll.end(), block.begin(), block.end());
    }
    within(fundamentalHz(roll, 48000, 2400), 95, 105, "roll 2 m/s over a 20 mm ripple: 100 Hz");

    // Not refreshed: fades out after the hold time.
    ms_contact_haptics_render(s.h, 0, nullptr, nullptr);
    const auto tail = s.render(48000);
    check(peak(tail, 24000) == 0 && !ms_contact_haptics_active(s.h), "contact not refreshed fades out after the hold");
    // Ended explicitly: silent within the smoothing time.
    ms_contact_haptics_contact(s.h, 9, &r);
    s.render(4800);
    ms_contact_haptics_end_contact(s.h, 9);
    const auto ended = s.render(4800);
    check(peak(ended, 1200) == 0, "ended contact silent after 20 ms");
}

void determinismAndSilence() {
    std::printf("Determinism, silence, allocation\n");
    auto scenario = [](std::uint32_t block) {
        Synth s(48000);
        ms_contact_impact im{};
        im.row = 0; im.impulse_ns = .8f; im.gain = 1; im.pan = -.4f; im.frame_offset = 137; im.mode_count = 2;
        im.mode_hz[0] = 140; im.mode_amplitude[0] = 1; im.mode_decay_seconds[0] = .3f;
        im.mode_hz[1] = 310; im.mode_amplitude[1] = .4f; im.mode_decay_seconds[1] = .1f;
        ms_contact_haptics_impact(s.h, &im);
        ms_contact_continuous c{};
        c.row = 0; c.normal_force_n = 15; c.slip_speed = 1.3f; c.rolling_speed = .4f; c.radius_m = .05f; c.gain = 1; c.pan = .5f;
        ms_contact_haptics_contact(s.h, 42, &c);
        std::vector<float> r;
        auto l = s.render(9600, block, &r);
        l.insert(l.end(), r.begin(), r.end());
        return l;
    };
    const auto a = scenario(512), b = scenario(512), odd = scenario(37);
    check(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0, "same calls give the same bits");
    check(std::memcmp(a.data(), odd.data(), a.size() * sizeof(float)) == 0, "the same bits for any render block size");
    check(peak(a) > 0, "the scenario is not silent");

    Synth s(48000);
    check(peak(s.render(4800)) == 0, "nothing submitted: silence");
    ms_contact_impact zero{};
    zero.row = 0; zero.gain = 1;
    ms_contact_haptics_impact(s.h, &zero);
    ms_contact_continuous still{};
    still.row = 0; still.normal_force_n = 30; still.gain = 1;
    ms_contact_haptics_contact(s.h, 1, &still);
    check(peak(s.render(4800)) == 0, "zero impulse and a contact at rest: silence");

    // No allocation in submit or render.
    Synth q(48000);
    std::vector<float> l(512), r(512);
    ms_contact_impact im{};
    im.row = 0; im.impulse_ns = 1; im.gain = 1; im.mode_count = 1;
    im.mode_hz[0] = 100; im.mode_amplitude[0] = 1; im.mode_decay_seconds[0] = .2f;
    ms_contact_continuous c{};
    c.row = 0; c.normal_force_n = 20; c.slip_speed = 1; c.gain = 1;
    const auto before = gAllocations.load();
    for (int i = 0; i < 200; ++i) {
        ms_contact_haptics_impact(q.h, &im);
        ms_contact_haptics_contact(q.h, std::uint64_t(1 + i % 20), &c);  // more ids than slots: replacement path too
        ms_contact_haptics_render(q.h, 512, l.data(), r.data());
    }
    ms_contact_haptics_resolve(q.h, "glass", "wood", nullptr);
    check(gAllocations.load() == before, "submit, render and resolve allocate nothing");

    // Pan: centre feeds both hands fully, an edge keeps the floor on the far hand.
    Synth pz(48000);
    ms_contact_impact left{};
    left.row = 0; left.impulse_ns = 1; left.gain = 1; left.pan = -1;
    ms_contact_haptics_impact(pz.h, &left);
    std::vector<float> rr;
    const auto ll = pz.render(4800, 512, &rr);
    within(peak(rr) / peak(ll), .119, .121, "full left: far hand at the floor (0.12)");
}

void tableTests() {
    std::printf("Table and names\n");
    Synth s(48000);
    std::ifstream f(MS_CONTACT_TABLE);
    std::stringstream text;
    text << f.rdbuf();
    const std::string t = text.str();
    std::uint32_t refused = 99;
    check(!t.empty() && ms_contact_haptics_load_table(s.h, t.data(), t.size(), &refused) == MS_OK, "the shipped table loads");
    check(refused == 0, "the shipped table has no refused line or field");
    check(ms_contact_haptics_row_count(s.h) >= 20, "the shipped table has every class");

    ms_contact_fallback taken{};
    const int32_t exact = ms_contact_haptics_resolve(s.h, "sheet_metal", "concrete", &taken);
    check(taken == MS_CONTACT_EXACT, "pair row found as given");
    check(ms_contact_haptics_resolve(s.h, "concrete", "sheet_metal", &taken) == exact && taken == MS_CONTACT_SWAPPED, "pair row found swapped");
    const int32_t wood = ms_contact_haptics_resolve(s.h, "wood", "wood", nullptr);
    (void)wood;
    char key[64];
    const int32_t glassWood = ms_contact_haptics_resolve(s.h, "glass", "wood", &taken);
    ms_contact_haptics_get_row(s.h, glassWood, nullptr, key, sizeof key);
    check(taken == MS_CONTACT_SOFTER_ALONE && std::strcmp(key, "wood") == 0, "missing pair: the softer class (wood under glass)");
    const int32_t unknown = ms_contact_haptics_resolve(s.h, "unobtanium", "glass", &taken);
    ms_contact_haptics_get_row(s.h, unknown, nullptr, key, sizeof key);
    check(taken == MS_CONTACT_HARDER_ALONE && std::strcmp(key, "glass") == 0, "unknown class: the known one");
    ms_contact_haptics_resolve(s.h, "unobtanium", "vibranium", &taken);
    check(taken == MS_CONTACT_GENERIC, "both unknown: generic");
    ms_contact_pair_params p;
    ms_contact_pair_params_default(&p);
    p.hardness = .15f;
    ms_contact_haptics_set_row(s.h, "rubber__generic", &p);
    const int32_t rg = ms_contact_haptics_resolve(s.h, "rubber", "thick_metal", &taken);
    ms_contact_haptics_get_row(s.h, rg, nullptr, key, sizeof key);
    check(taken == MS_CONTACT_SOFTER_GENERIC && std::strcmp(key, "rubber__generic") == 0, "softer class with the generic partner");
    std::uint64_t counts[MS_CONTACT_FALLBACK_COUNT];
    ms_contact_haptics_fallback_counts(s.h, counts);
    check(counts[MS_CONTACT_EXACT] == 1 && counts[MS_CONTACT_SWAPPED] == 1 && counts[MS_CONTACT_GENERIC] == 1, "every fallback counted");

    const char bad[] = "generic hardness=2\nwood transient_hz=abc colour=3 body_gain=0.2\nBad-Key x=1\n";
    std::uint32_t r2 = 0;
    ms_contact_haptics_load_table(s.h, bad, sizeof bad - 1, &r2);
    check(r2 == 4, "bad value, unknown field, bad key refused one by one");
    ms_contact_pair_params w;
    ms_contact_haptics_get_row(s.h, ms_contact_haptics_resolve(s.h, "wood", "wood", nullptr), &w, nullptr, 0);
    within(w.body_gain, .1999, .2001, "the good field on a line with bad ones still loads");
    within(w.transient_hz, 150, 150, "a refused field keeps the row's value");

    char name[96];
    const std::size_t n = ms_contact_haptics_bank_name(MS_CONTACT_HAPTICS_SCRAPE, "sheet_metal", "concrete",
                                                       ms_contact_haptics_weight(s.h, exact, 2.f), name, sizeof name);
    check(n > 0 && std::strcmp(name, "contact.scrape.sheet_metal__concrete.heavy") == 0, "bank name");
    check(ms_contact_haptics_weight(s.h, exact, .1f) == MS_CONTACT_LIGHT && ms_contact_haptics_weight(s.h, exact, .5f) == MS_CONTACT_MEDIUM,
          "light below half the reference impulse, medium around it");
    check(ms_contact_haptics_bank_name(MS_CONTACT_HAPTICS_IMPACT, "Bad", "wood", MS_CONTACT_LIGHT, name, sizeof name) == 0, "bad class refused");
}

}  // namespace

int main() {
    weightingTests();
    transientTests();
    continuousTests();
    determinismAndSilence();
    tableTests();
    if (failures) std::printf("%d failure(s)\n", failures);
    else std::printf("all contact haptics tests passed\n");
    return failures ? 1 : 0;
}
