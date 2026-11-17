// HRTF catalogue tests: features, distances, ranking, shortlists and the file, on sphere heads of several sizes (which need no data)
// and on the vendored packs when they are present (an LFS checkout without them skips that part). MS_TEST_HRTF_DIR overrides
// where the packs are looked for.
#include "marathon_spatial/marathon_spatial_hrtf_catalogue.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}

ms_hrtf* sphere(float radius) {
    ms_hrtf* h = nullptr;
    return ms_hrtf_create_sphere(radius, 48000.0f, &h) == MS_OK ? h : nullptr;
}
}  // namespace

int main() {
    const float radii[] = {0.0750f, 0.0800f, 0.0875f, 0.0950f, 0.1000f};
    ms_hrtf_catalogue* c = nullptr;
    check(ms_hrtf_catalogue_create(&c) == MS_OK, "a catalogue is made");

    // Features of sphere heads: ITD grows to the side and with size; the estimated width follows the true one.
    std::vector<ms_hrtf_features> features;
    for (const float r : radii) {
        ms_hrtf* h = sphere(r);
        ms_hrtf_features f{};
        check(h && ms_hrtf_compute_features(h, &f) == MS_OK, "a sphere is described");
        features.push_back(f);
        char id[32];
        std::snprintf(id, sizeof id, "sphere:%.4f", r);
        check(ms_hrtf_catalogue_add_set(c, id, h, nullptr) == MS_OK, "a sphere is catalogued");
        ms_hrtf_release(h);
    }
    const auto& mid = features[2];
    check(std::fabs(mid.itd_us[0]) < 30.0f && std::fabs(mid.itd_us[12]) < 30.0f, "no ITD straight ahead or behind");
    check(mid.itd_us[6] > 500.0f && mid.itd_us[6] < 850.0f, "ITD at 90 degrees is a human head's");
    check(mid.itd_us[3] > 200.0f && mid.itd_us[3] < mid.itd_us[6], "ITD grows toward the side");
    check(mid.ild_db[6] > 3.0f && std::fabs(mid.ild_db[0]) < 1.0f, "ILD is to the side, none ahead");
    bool grows = true, tracks = true;
    for (std::size_t i = 0; i < features.size(); ++i) {
        if (i && features[i].itd_us[6] <= features[i - 1].itd_us[6]) grows = false;
        const float truth = radii[i] * (0.152f / 0.0875f);
        if (std::fabs(features[i].estimated_head_width_m - truth) > 0.12f * truth) tracks = false;
        std::printf("    sphere %.4f m: ITD90 %.0f us, width %.4f (true %.4f)\n", radii[i], features[i].itd_us[6],
                    features[i].estimated_head_width_m, truth);
    }
    check(grows, "a bigger head has a bigger ITD");
    check(tracks, "the estimated width is within 12 % of the sphere's");

    // Distance: zero to itself, symmetric, and growing with the difference in size.
    check(ms_hrtf_features_distance(&mid, &mid) == 0.0f, "a head is no distance from itself");
    check(ms_hrtf_catalogue_distance(c, 1, 3) == ms_hrtf_catalogue_distance(c, 3, 1), "distance is symmetric");
    check(ms_hrtf_catalogue_distance(c, 2, 3) < ms_hrtf_catalogue_distance(c, 2, 4) &&
              ms_hrtf_catalogue_distance(c, 2, 1) < ms_hrtf_catalogue_distance(c, 2, 0),
          "distance grows with the difference in size");
    check(ms_hrtf_catalogue_distance(c, 0, 9) < 0.0f, "an index out of range gives a negative distance");

    // Ranking by head width: a 0.165 m head is closest to the 0.095 m sphere (0.165 m on the fitting scale).
    uint32_t order[8];
    float dist[8];
    ms_hrtf_anthropometry listener{0.165f, 0.0f, 0.0f};
    check(ms_hrtf_catalogue_rank(c, &listener, order, dist, 8) == 5, "every head is ranked");
    check(order[0] == 3 && dist[0] < dist[1] && dist[1] <= dist[2], "the closest head width comes first");
    ms_hrtf_anthropometry nobody{0.0f, 0.0f, 0.0f};
    ms_hrtf_catalogue_rank(c, &nobody, order, dist, 8);
    check(order[0] == 0 && order[4] == 4 && dist[0] < 0.0f, "with no sizes the catalogue's order stays");

    // Measured anthropometry wins over the estimate; depth and pinna count when both sides know them.
    ms_hrtf_catalogue_entry e{};
    ms_hrtf_catalogue_get(c, 2, &e);
    std::snprintf(e.id, sizeof e.id, "measured");
    e.anthropometry = ms_hrtf_anthropometry{0.140f, 0.190f, 0.064f};
    check(ms_hrtf_catalogue_add(c, &e) == MS_OK && ms_hrtf_catalogue_count(c) == 6, "a measured head is added");
    check(ms_hrtf_catalogue_add(c, &e) == MS_OK && ms_hrtf_catalogue_count(c) == 6, "the same id replaces, not duplicates");
    ms_hrtf_anthropometry small{0.140f, 0.190f, 0.064f};
    ms_hrtf_catalogue_rank(c, &small, order, dist, 8);
    check(order[0] == 5 && dist[0] < 0.01f, "a listener with the measured head's sizes ranks it first");
    ms_hrtf_anthropometry earOnly{0.0f, 0.0f, 0.070f};
    check(ms_hrtf_anthropometry_distance(&earOnly, &e) > 1.0f, "a pinna 6 mm longer is over a standard deviation away");
    ms_hrtf_catalogue_entry other{};
    ms_hrtf_catalogue_get(c, 0, &other);
    check(ms_hrtf_anthropometry_distance(&earOnly, &other) < 0.0f, "no shared size gives a negative distance");

    // Shortlist: varied heads, the closest first.
    uint32_t field[8];
    const uint32_t n = ms_hrtf_catalogue_shortlist(c, &listener, 0, 3, field);
    check(n == 3 && field[0] == 3, "a shortlist starts at the closest head");
    bool spans = false;
    for (uint32_t i = 0; i < n; ++i) spans = spans || field[i] == 0;
    check(spans, "a shortlist reaches the most different head");
    check(ms_hrtf_catalogue_shortlist(c, &listener, 2, 5, field) == 2, "a shortlist never exceeds its pool");
    uint32_t index = 0;
    check(ms_hrtf_catalogue_find(c, "measured", &index) == MS_OK && index == 5, "an entry is found by id");
    check(ms_hrtf_catalogue_find(c, "nobody", &index) == MS_ERR_NOT_FOUND, "a missing id is not found");

    // The file: entries round-trip exactly; anything else is refused.
    char path[] = "/tmp/ms_catalogue_XXXXXX";
    const int fd = mkstemp(path);
    if (fd >= 0) close(fd);
    check(ms_hrtf_catalogue_save(c, path) == MS_OK, "a catalogue is saved");
    ms_hrtf_catalogue* back = nullptr;
    check(ms_hrtf_catalogue_load(path, &back) == MS_OK && ms_hrtf_catalogue_count(back) == 6, "a catalogue loads");
    bool same = back != nullptr;
    for (uint32_t i = 0; same && i < 6; ++i) {
        ms_hrtf_catalogue_entry a{}, b{};
        ms_hrtf_catalogue_get(c, i, &a);
        ms_hrtf_catalogue_get(back, i, &b);
        same = std::memcmp(&a, &b, sizeof a) == 0;
    }
    check(same, "entries round-trip exactly");
    std::FILE* f = std::fopen(path, "r+b");
    if (f) {
        std::fputc('X', f);
        std::fclose(f);
    }
    ms_hrtf_catalogue* bad = nullptr;
    check(ms_hrtf_catalogue_load(path, &bad) == MS_ERR_BAD_FILE && !bad, "a damaged header is refused");
    std::remove(path);
    check(ms_hrtf_catalogue_load(path, &bad) == MS_ERR_NOT_FOUND, "a missing file is not found");
    ms_hrtf_catalogue_entry size{};
    check(sizeof size < 400, "an entry is under 400 bytes, so 200 heads take under 80 kB");
    ms_hrtf_catalogue_destroy(back);

    // The vendored packs, when present: measured pinnae give notches in the 5-12 kHz band, and fitting a head to another width
    // moves its ITD but not its notches.
    const char* dir = std::getenv("MS_TEST_HRTF_DIR") ? std::getenv("MS_TEST_HRTF_DIR") : MS_DATA_DIR;
    int packs = 0;
    for (const char* name : {"sadie2_d1_ku100.mshrtf", "sadie2_d2_kemar.mshrtf", "sadie2_h3.mshrtf", "mit_kemar.mshrtf"}) {
        ms_hrtf* h = nullptr;
        if (ms_hrtf_load((std::string(dir) + "/" + name).c_str(), 48000.0f, &h) != MS_OK) continue;
        ++packs;
        ms_hrtf_features p{};
        ms_hrtf_compute_features(h, &p);
        int notches = 0;
        for (const float hz : p.notch_hz) notches += hz >= 5000.0f && hz <= 12000.0f;
        std::printf("    %s: ITD90 %.0f us, width %.4f, ILD90 %.1f dB, notches %.0f %.0f %.0f Hz\n", name, p.itd_us[6], p.estimated_head_width_m,
                    p.ild_db[6], p.notch_hz[0], p.notch_hz[1], p.notch_hz[2]);
        check(notches >= 1, "a measured head has a pinna notch ahead");
        check(p.estimated_head_width_m > 0.12f && p.estimated_head_width_m < 0.20f, "a measured head's estimated width is human");
        ms_hrtf* wide = nullptr;
        ms_hrtf_features w{};
        if (ms_hrtf_fit_head(h, 0.175f, &wide) == MS_OK && ms_hrtf_compute_features(wide, &w) == MS_OK) {
            check(w.itd_us[6] > p.itd_us[6] * 1.02f || p.estimated_head_width_m > 0.175f, "fitting to a wider head raises the ITD");
            check(std::memcmp(w.notch_hz, p.notch_hz, sizeof w.notch_hz) == 0, "fitting keeps the pinna notches");
        }
        ms_hrtf_release(wide);
        ms_hrtf_catalogue_add_set(c, name, h, nullptr);
        ms_hrtf_release(h);
    }
    if (packs >= 2) {
        uint32_t a = 0, b = 0, s = 0;
        ms_hrtf_catalogue_find(c, "sadie2_d2_kemar.mshrtf", &a);
        ms_hrtf_catalogue_find(c, "mit_kemar.mshrtf", &b);
        ms_hrtf_catalogue_find(c, "sphere:0.0875", &s);
        if (ms_hrtf_catalogue_find(c, "sadie2_d2_kemar.mshrtf", &a) == MS_OK && ms_hrtf_catalogue_find(c, "mit_kemar.mshrtf", &b) == MS_OK)
            check(ms_hrtf_catalogue_distance(c, a, b) < ms_hrtf_catalogue_distance(c, a, s),
                  "two KEMAR measurements are closer to each other than to a sphere");
    } else {
        std::printf("    (vendored packs not present here: the measured-head checks were skipped)\n");
    }
    ms_hrtf_catalogue_destroy(c);
    std::printf(failures ? "%d failed\n" : "all passed\n", failures);
    return failures ? 1 : 0;
}
