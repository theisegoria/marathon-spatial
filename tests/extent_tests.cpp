// SPDX-License-Identifier: Apache-2.0
// Source extent (ms_source_params.extent_degrees): a point source is untouched, a wide one is less lateralised and less
// coherent between the ears at the same energy, and the parameter is validated. Renders into memory with the rigid-sphere
// HRTF, so it needs no data files and opens no device.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "RtProbe.h"
#include "marathon_spatial/marathon_spatial.h"

namespace {

int failures = 0;

void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr float kRate = 48000.0f;
constexpr std::uint32_t kFrames = 48000;
constexpr std::uint32_t kSkip = 4800;  // Measure after the first 0.1 s.

struct Stereo {
    std::vector<float> left, right;
};

std::vector<float> noise() {
    std::vector<float> x(kFrames);
    std::uint32_t r = 12345;
    for (float& v : x) {
        r = r * 1664525u + 1013904223u;
        v = static_cast<float>((r >> 8) / 16777216.0 - 0.5);
    }
    return x;
}

// One looping noise source; extent < 0 leaves the parameter at its default.
Stereo render(ms_vec3 position, std::uint32_t mode, float extent, ms_hrtf* shared = nullptr) {
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    ms_engine* e = nullptr;
    ms_engine_create(&d, &e);
    if (shared) {
        ms_engine_set_hrtf(e, shared);
    } else {
        ms_hrtf* sphere = nullptr;
        ms_hrtf_create_sphere(0.0875f, kRate, &sphere);
        ms_engine_set_hrtf(e, sphere);
        ms_hrtf_release(sphere);
    }
    const std::vector<float> x = noise();
    ms_buffer b;
    ms_buffer_create(e, x.data(), x.size(), 1, kRate, &b);
    ms_source s;
    ms_source_create(e, &s);
    ms_source_params p;
    ms_source_params_default(&p);
    p.position = position;
    p.mode = mode;
    p.distance_model = MS_DISTANCE_NONE;
    if (extent >= 0.0f) p.extent_degrees = extent;
    ms_source_set_params(e, s, &p);
    ms_source_set_buffer(e, s, b, 0, 1);
    ms_source_play(e, s, 0);
    ms_engine_commit(e);
    Stereo out{std::vector<float>(kFrames), std::vector<float>(kFrames)};
    ms_engine_render(e, out.left.data(), out.right.data(), kFrames);
    ms_engine_destroy(e);
    return out;
}

double energy(const std::vector<float>& x) {
    double sum = 0.0;
    for (std::size_t i = kSkip; i < x.size(); ++i) sum += static_cast<double>(x[i]) * x[i];
    return sum;
}

// Peak of the normalised cross-correlation within +-1 ms: interaural coherence.
double coherence(const Stereo& s) {
    const double norm = std::sqrt(energy(s.left) * energy(s.right));
    double best = 0.0;
    for (int lag = -48; lag <= 48; ++lag) {
        double sum = 0.0;
        for (std::size_t i = kSkip + 48; i + 48 < s.left.size(); ++i) sum += static_cast<double>(s.left[i]) * s.right[i + lag];
        best = std::max(best, std::fabs(sum) / norm);
    }
    return best;
}

void pointUnchanged() {
    std::printf("== extent 0 renders exactly as a point source\n");
    for (const std::uint32_t mode : {MS_SPATIAL_HRTF, MS_SPATIAL_AMBISONIC}) {
        ms_hrtf* sphere = nullptr;
        ms_hrtf_create_sphere(0.0875f, kRate, &sphere);
        const Stereo a = render({3, 0.5f, -1}, mode, -1.0f, sphere), b = render({3, 0.5f, -1}, mode, 0.0f, sphere);
        ms_hrtf_release(sphere);
        float worst = 0.0f;
        for (std::uint32_t i = 0; i < kFrames; ++i)
            worst = std::max({worst, std::fabs(a.left[i] - b.left[i]), std::fabs(a.right[i] - b.right[i])});
        const bool same = std::memcmp(a.left.data(), b.left.data(), kFrames * sizeof(float)) == 0 &&
                          std::memcmp(a.right.data(), b.right.data(), kFrames * sizeof(float)) == 0;
        std::printf("     %s: default and explicit 0, largest difference %g\n", mode == MS_SPATIAL_HRTF ? "hrtf" : "ambisonic", worst);
        // One HRTF object for both: two builds of the sphere set can differ in the last bit, which is not extent's doing.
        check(same, "default and extent 0 give bit-identical output");
    }
}

void wideIsWider() {
    for (const std::uint32_t mode : {MS_SPATIAL_HRTF, MS_SPATIAL_AMBISONIC}) {
        std::printf("== a wide source at the side, %s\n", mode == MS_SPATIAL_HRTF ? "convolved voice" : "ambisonic mix");
        const ms_vec3 side{2.598f, 0, -1.5f};  // 60 degrees to the right: at 90 a rigid sphere has a bright spot at the far ear.
        const Stereo point = render(side, mode, 0.0f), wide = render(side, mode, 90.0f), widest = render(side, mode, 180.0f);
        const auto report = [](const char* name, const Stereo& s, double& ratioDb, double& total, double& coh) {
            const double l = energy(s.left), r = energy(s.right);
            ratioDb = 10.0 * std::log10(r / l);
            total = l + r;
            coh = coherence(s);
            std::printf("     %-8s right/left %6.2f dB, coherence %.3f, energy %.4g\n", name, ratioDb, coh, total);
        };
        double pr, pe, pc, wr, we, wc, xr, xe, xc;
        report("point", point, pr, pe, pc);
        report("90 deg", wide, wr, we, wc);
        report("180 deg", widest, xr, xe, xc);
        check(wr < pr - 1.0 && xr < wr, "wider is less lateralised (smaller right/left energy ratio)");
        check(wr > 0.0, "a 90-degree source still leans to its side: the centre direction is kept");
        check(wc < pc - 0.05 && xc < pc - 0.05, "wider has lower interaural coherence");
        const double dbWide = 10.0 * std::log10(we / pe), dbWidest = 10.0 * std::log10(xe / pe);
        std::printf("     energy change %+.2f dB at 90, %+.2f dB at 180\n", dbWide, dbWidest);
        check(std::fabs(dbWide) <= 1.0 && std::fabs(dbWidest) <= 1.0, "total energy within 1 dB of the point source");
    }
    std::printf("== a wide source in front stays centred\n");
    const Stereo front = render({0, 0, -3}, MS_SPATIAL_HRTF, 150.0f);
    const double ratio = 10.0 * std::log10(energy(front.right) / energy(front.left));
    std::printf("     right/left %.2f dB\n", ratio);
    check(std::fabs(ratio) < 0.5, "balanced between the ears");
}

void changesAreClean() {
    std::printf("== extent changing while playing\n");
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    ms_engine* e = nullptr;
    ms_engine_create(&d, &e);
    ms_hrtf* sphere = nullptr;
    ms_hrtf_create_sphere(0.0875f, kRate, &sphere);
    ms_engine_set_hrtf(e, sphere);
    ms_hrtf_release(sphere);
    const std::vector<float> x = noise();
    ms_buffer b;
    ms_buffer_create(e, x.data(), x.size(), 1, kRate, &b);
    ms_source s;
    ms_source_create(e, &s);
    ms_source_params p;
    ms_source_params_default(&p);
    p.position = {2, 0, -2};
    p.distance_model = MS_DISTANCE_NONE;
    ms_source_set_params(e, s, &p);
    ms_source_set_buffer(e, s, b, 0, 1);
    ms_source_play(e, s, 0);
    ms_engine_commit(e);
    std::vector<float> l(512), r(512);
    rt_probe_reset();
    bool finite = true;
    float peak = 0.0f;
    const float sweep[] = {0, 30, 90, 180, 45, 0, 0, 120, 0};
    for (const float extent : sweep) {
        p.extent_degrees = extent;
        ms_source_set_params(e, s, &p);
        ms_engine_commit(e);
        for (int i = 0; i < 8; ++i) {
            rt_probe_watch_this_thread();
            ms_engine_render(e, l.data(), r.data(), 512);
            rt_probe_stop();
            for (std::size_t t = 0; t < l.size(); ++t) {
                finite = finite && std::isfinite(l[t]) && std::isfinite(r[t]);
                peak = std::max({peak, std::fabs(l[t]), std::fabs(r[t])});
            }
        }
    }
    ms_engine_destroy(e);
    const unsigned long long forbidden = rt_probe_count();
    std::printf("     peak %.3f, allocations or blocking calls while rendering %llu\n", peak, forbidden);
    check(finite && peak < 4.0f, "a sweep of extents stays finite and bounded");
    check(forbidden == 0, "the render side neither allocates nor blocks");
}

void validation() {
    std::printf("== extent_degrees validation\n");
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    ms_engine* e = nullptr;
    ms_engine_create(&d, &e);
    ms_source s;
    ms_source_create(e, &s);
    ms_source_params p;
    ms_source_params_default(&p);
    check(p.extent_degrees == 0.0f, "the default is 0, a point source");
    const auto status = [&](float extent) {
        ms_source_params q = p;
        q.extent_degrees = extent;
        return ms_source_set_params(e, s, &q);
    };
    check(status(0.0f) == MS_OK && status(45.0f) == MS_OK && status(180.0f) == MS_OK, "0, 45 and 180 accepted");
    check(status(-1.0f) == MS_ERR_INVALID_ARGUMENT, "negative refused");
    check(status(NAN) == MS_ERR_INVALID_ARGUMENT, "NaN refused");
    check(status(INFINITY) == MS_ERR_INVALID_ARGUMENT, "infinity refused");
    check(status(180.5f) == MS_ERR_INVALID_ARGUMENT, "past 180 refused");
    ms_source_params got;
    ms_source_get_params(e, s, &got);
    check(got.extent_degrees == 180.0f, "a refused value leaves the last accepted one");
    ms_engine_destroy(e);
}

}  // namespace

int main() {
    pointUnchanged();
    wideIsWider();
    changesAreClean();
    validation();
    std::printf(failures ? "%d FAILED\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
