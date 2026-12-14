// Room floor tests: decay, level, coherence between the ears, and silence.
#include "marathon_spatial/marathon_spatial_room.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
constexpr float kRate = 48000.0f;
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
void within(double v, double lo, double hi, const char* what) {
    const bool ok = v >= lo && v <= hi;
    std::printf("%s %-56s %.4g in [%.4g, %.4g]\n", ok ? "  ok" : "FAIL", what, v, lo, hi);
    if (!ok) ++failures;
}
// The tail of an impulse, both ears, tail only.
void impulse(const ms_room_floor_params& p, std::vector<float>& l, std::vector<float>& r) {
    ms_room_floor* room = nullptr;
    ms_room_floor_create(kRate, &p, &room);
    const std::size_t n = std::size_t(kRate * 2);
    l.assign(n, 0.0f);
    r.assign(n, 0.0f);
    l[0] = r[0] = 1.0f;
    // The last block is short: 96000 frames is not a whole number of 512s, and a full one would run off both vectors.
    for (std::size_t at = 0; at < n; at += 512)
        ms_room_floor_process(room, l.data() + at, r.data() + at, std::uint32_t(std::min<std::size_t>(512, n - at)), at);
    l[0] -= 1.0f;
    r[0] -= 1.0f;
    ms_room_floor_destroy(room);
}
double energy(const std::vector<float>& x, double from, double to) {
    double e = 0;
    for (std::size_t n = std::size_t(from * kRate); n < std::size_t(to * kRate) && n < x.size(); ++n) e += double(x[n]) * x[n];
    return e;
}
}  // namespace

int main() {
    ms_room_floor_params p;
    ms_room_floor_params_default(&p);
    std::vector<float> l, r;
    impulse(p, l, r);
    // Decay: energy in 50 ms windows falls 60 dB per RT60 (broadband, so a little faster than the mid band).
    const double early = energy(l, 0.05, 0.10) + energy(r, 0.05, 0.10), later = energy(l, 0.25, 0.30) + energy(r, 0.25, 0.30);
    const double slope = 10 * std::log10(later / early) / 0.2;
    within(-60.0 / slope, 0.2, p.rt60_seconds * 1.15, "decay time, s (60 dB at the measured slope)");
    int first = -1;
    for (std::size_t n = 0; n < l.size(); ++n) if (std::fabs(l[n]) > 1e-6f) { first = int(n); break; }
    within(first / double(kRate) * 1000, p.predelay_ms, p.predelay_ms + 15, "the tail starts after the pre-delay, ms");
    const double total = energy(l, 0, 2) + energy(r, 0, 2);
    within(10 * std::log10(total / 2), p.level_db - 1, p.level_db + 1, "tail energy against the dry impulse, dB");
    // Coherence: correlate the ears in a low band and in a high band.
    const auto band = [&](double lowHz, double highHz) {
        std::vector<double> a(l.size()), b(r.size());
        double la = 0, lb = 0, ha = 0, hb = 0;
        const double cl = std::exp(-2 * M_PI * highHz / kRate), ch = std::exp(-2 * M_PI * lowHz / kRate);
        double pa = 0, pb = 0;
        for (std::size_t n = 0; n < l.size(); ++n) {
            la = (1 - cl) * l[n] + cl * la; lb = (1 - cl) * r[n] + cl * lb;  // low-pass at highHz
            ha = ch * (ha + la - pa); hb = ch * (hb + lb - pb); pa = la; pb = lb;  // then high-pass at lowHz
            a[n] = ha; b[n] = hb;
        }
        double ab = 0, aa = 0, bb = 0;
        for (std::size_t n = std::size_t(0.03 * kRate); n < std::size_t(0.5 * kRate); ++n) { ab += a[n] * b[n]; aa += a[n] * a[n]; bb += b[n] * b[n]; }
        return ab / std::sqrt(aa * bb + 1e-30);
    };
    const double low = band(80, 200), high = band(3000, 6000);
    std::printf("  ear correlation: %.2f at 80-200 Hz, %.2f at 3-6 kHz\n", low, high);
    check(low > 0.6, "the ears agree in the bass, as in a diffuse field");
    check(std::fabs(high) < 0.3, "and diverge in the treble");
    // Off, and silence.
    ms_room_floor_params off = p;
    off.level_db = -40;
    impulse(off, l, r);
    check(energy(l, 0, 2) == 0 && energy(r, 0, 2) == 0, "level -40 dB is off");
    ms_room_floor* room = nullptr;
    check(ms_room_floor_create(kRate, nullptr, &room) == MS_OK, "default params");
    std::vector<float> z(4096, 0.0f), z2(4096, 0.0f);
    ms_room_floor_process(room, z.data(), z2.data(), 4096, 0);
    bool silent = true;
    for (float v : z) silent &= v == 0.0f;
    check(silent, "silence in, silence out");
    ms_room_floor_params wild = p;
    wild.rt60_seconds = NAN;
    check(ms_room_floor_set_params(room, &wild) == MS_OK, "wild params are clamped");
    ms_room_floor_destroy(room);
    check(ms_room_floor_create(10.0f, nullptr, &room) == MS_ERR_INVALID_ARGUMENT, "a 10 Hz rate is refused");
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
