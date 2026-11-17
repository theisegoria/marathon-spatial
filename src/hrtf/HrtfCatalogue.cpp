// SPDX-License-Identifier: Apache-2.0
// The HRTF catalogue: a few hundred bytes describing each head, for ranking and shortlisting heads without loading them.
#include "marathon_spatial/marathon_spatial_hrtf_catalogue.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <limits>
#include <new>
#include <numeric>
#include <vector>

#include "hrtf/HrtfSet.hpp"

using mspatial::core::Vec3;
using mspatial::hrtf::HrtfSet;
using mspatial::hrtf::Neighbours;

struct ms_hrtf_catalogue {
    std::vector<ms_hrtf_catalogue_entry> entries;
};

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kSpeed = 343.0;
// Population spread of the sizes, from the CIPIC anthropometry (x1, x3, d5), rounded: a step of one is one standard deviation.
constexpr double kWidthSd = 0.0095, kDepthSd = 0.012, kPinnaSd = 0.0051;
constexpr std::uint32_t kMagic = 0x4348534D;  // "MSHC"
constexpr std::uint32_t kVersion = 1;

const HrtfSet& asSet(const ms_hrtf* h) { return *reinterpret_cast<const HrtfSet*>(h); }

// Direction in the head frame (+x right, +y up, +z behind) for azimuth to the right and elevation up, degrees.
Vec3 direction(double azimuth, double elevation) {
    const double a = azimuth * kPi / 180.0, e = elevation * kPi / 180.0;
    return {static_cast<float>(std::cos(e) * std::sin(a)), static_cast<float>(std::sin(e)), static_cast<float>(-std::cos(e) * std::cos(a))};
}

// |H(f)|^2 of one measured filter.
double power(const HrtfSet& s, std::uint32_t d, int ear, double hz) {
    const float* f = s.filters.data() + (static_cast<std::size_t>(d) * 2 + static_cast<std::size_t>(ear)) * s.taps;
    const double w = 2.0 * kPi * hz / s.sampleRate;
    std::complex<double> sum = 0.0, step = std::polar(1.0, -w), turn = 1.0;
    for (std::uint32_t t = 0; t < s.taps; ++t) {
        sum += static_cast<double>(f[t]) * turn;
        turn *= step;
    }
    return std::norm(sum);
}

double onset(const HrtfSet& s, std::uint32_t d, int ear) {
    return s.delays.size() ? s.delays[static_cast<std::size_t>(d) * 2 + static_cast<std::size_t>(ear)] : 0.0;
}

// The first pinna notch: the deepest dip, at least 3 dB below the spectrum smoothed over two thirds of an octave, from 5 to 12 kHz.
float notch(const HrtfSet& s, const Neighbours& n) {
    constexpr int kPoints = 97;  // 3 to 16 kHz on a log grid, about a fortieth of an octave apart.
    const double lo = 3000.0, hi = std::min(16000.0, 0.45 * s.sampleRate);
    if (hi < 12500.0) return 0.0f;
    std::vector<double> hz(kPoints), db(kPoints, 0.0);
    for (int i = 0; i < kPoints; ++i) hz[static_cast<std::size_t>(i)] = lo * std::pow(hi / lo, i / double(kPoints - 1));
    for (int k = 0; k < 4; ++k) {
        if (n.weight[k] <= 0.0f) continue;
        for (int i = 0; i < kPoints; ++i) {
            const double p = 0.5 * (power(s, n.index[k], 0, hz[std::size_t(i)]) + power(s, n.index[k], 1, hz[std::size_t(i)]));
            db[std::size_t(i)] += n.weight[k] * 10.0 * std::log10(p + 1e-12);
        }
    }
    const double perOctave = (kPoints - 1) / std::log2(hi / lo);
    const int half = std::max(1, int(std::lround(perOctave / 3.0)));
    double bestDepth = 3.0;
    float best = 0.0f;
    for (int i = 1; i + 1 < kPoints; ++i) {
        const double f = hz[std::size_t(i)];
        if (f < 5000.0 || f > 12000.0 || db[std::size_t(i)] > db[std::size_t(i - 1)] || db[std::size_t(i)] > db[std::size_t(i + 1)]) continue;
        double sum = 0.0;
        int count = 0;
        for (int j = std::max(0, i - half); j <= std::min(kPoints - 1, i + half); ++j, ++count) sum += db[std::size_t(j)];
        // The baseline is the mean around the dip with the dip's own neighbourhood held at its edges, so the notch does not pull it down.
        const double edges = 0.5 * (db[std::size_t(std::max(0, i - half))] + db[std::size_t(std::min(kPoints - 1, i + half))]);
        const double baseline = std::max(sum / count, edges);
        const double depth = baseline - db[std::size_t(i)];
        if (depth > bestDepth) {
            bestDepth = depth;
            best = static_cast<float>(f);
        }
    }
    return best;
}

void copyText(char (&out)[64], const char* text) { std::snprintf(out, sizeof out, "%s", text ? text : ""); }

bool finite(const ms_hrtf_features& f) {
    const float* p = reinterpret_cast<const float*>(&f);
    for (std::size_t i = 0; i < sizeof f / sizeof(float); ++i)
        if (!std::isfinite(p[i])) return false;
    return true;
}

}  // namespace

extern "C" {

ms_status ms_hrtf_compute_features(const ms_hrtf* hrtf, ms_hrtf_features* out) {
    if (!hrtf || !out) return MS_ERR_INVALID_ARGUMENT;
    const HrtfSet& s = asSet(hrtf);
    *out = ms_hrtf_features{};
    if (!s.directions || !s.taps || !(s.sampleRate > 0.0f)) return MS_ERR_INVALID_ARGUMENT;
    float largest = 0.0f;
    for (std::uint32_t i = 0; i < MS_HRTF_FEATURE_AZIMUTHS; ++i) {
        Neighbours n{};
        s.query(direction(15.0 * i, 0.0), n);
        double itd = 0.0, left = 0.0, right = 0.0;
        for (int k = 0; k < 4; ++k) {
            if (n.weight[k] <= 0.0f) continue;
            itd += n.weight[k] * (onset(s, n.index[k], 0) - onset(s, n.index[k], 1));
            for (double hz = 2000.0; hz <= std::min(10000.0, 0.45 * s.sampleRate); hz *= 1.122) {  // Sixth-octave steps.
                left += n.weight[k] * power(s, n.index[k], 0, hz);
                right += n.weight[k] * power(s, n.index[k], 1, hz);
            }
        }
        out->itd_us[i] = static_cast<float>(1e6 * itd / s.sampleRate);
        out->ild_db[i] = static_cast<float>(10.0 * std::log10((right + 1e-12) / (left + 1e-12)));
        largest = std::max(largest, out->itd_us[i]);
    }
    for (std::uint32_t i = 0; i < MS_HRTF_FEATURE_NOTCHES; ++i) {
        Neighbours n{};
        s.query(direction(0.0, -30.0 + 30.0 * i), n);
        out->notch_hz[i] = notch(s, n);
    }
    // Woodworth at 90 degrees: ITD = r / c (pi / 2 + 1); then the width on ms_hrtf_fit_head's scale.
    const double radius = 1e-6 * largest * kSpeed / (kPi / 2.0 + 1.0);
    out->estimated_head_width_m = static_cast<float>(radius * (0.152 / 0.0875));
    return MS_OK;
}

float ms_hrtf_features_distance(const ms_hrtf_features* a, const ms_hrtf_features* b) {
    if (!a || !b) return -1.0f;
    double itd = 0.0, ild = 0.0, notches = 0.0;
    for (std::uint32_t i = 0; i < MS_HRTF_FEATURE_AZIMUTHS; ++i) {
        itd += std::pow((a->itd_us[i] - b->itd_us[i]) / 40.0, 2.0);
        ild += std::pow((a->ild_db[i] - b->ild_db[i]) / 2.0, 2.0);
    }
    for (std::uint32_t i = 0; i < MS_HRTF_FEATURE_NOTCHES; ++i) {
        const bool ha = a->notch_hz[i] > 0.0f, hb = b->notch_hz[i] > 0.0f;
        if (ha && hb) notches += std::pow(std::log2(a->notch_hz[i] / b->notch_hz[i]) * 6.0, 2.0);
        else if (ha != hb) notches += 1.5 * 1.5;
    }
    // Each kind of cue weighs the same, however many numbers describe it.
    const double total = itd / MS_HRTF_FEATURE_AZIMUTHS + ild / MS_HRTF_FEATURE_AZIMUTHS + notches / MS_HRTF_FEATURE_NOTCHES;
    return static_cast<float>(std::sqrt(total / 3.0));
}

float ms_hrtf_anthropometry_distance(const ms_hrtf_anthropometry* listener, const ms_hrtf_catalogue_entry* entry) {
    if (!listener || !entry) return -1.0f;
    const ms_hrtf_anthropometry& m = entry->anthropometry;
    const float width = m.head_width_m > 0.0f ? m.head_width_m : entry->features.estimated_head_width_m;
    double sum = 0.0;
    int count = 0;
    const auto add = [&](float x, float y, double sd) {
        if (x > 0.0f && y > 0.0f) {
            sum += std::pow((x - y) / sd, 2.0);
            ++count;
        }
    };
    add(listener->head_width_m, width, kWidthSd);
    add(listener->head_depth_m, m.head_depth_m, kDepthSd);
    add(listener->pinna_height_m, m.pinna_height_m, kPinnaSd);
    return count ? static_cast<float>(std::sqrt(sum / count)) : -1.0f;
}

ms_status ms_hrtf_catalogue_create(ms_hrtf_catalogue** catalogue) {
    if (!catalogue) return MS_ERR_INVALID_ARGUMENT;
    *catalogue = new (std::nothrow) ms_hrtf_catalogue;
    return *catalogue ? MS_OK : MS_ERR_OUT_OF_MEMORY;
}

void ms_hrtf_catalogue_destroy(ms_hrtf_catalogue* catalogue) { delete catalogue; }

ms_status ms_hrtf_catalogue_add(ms_hrtf_catalogue* c, const ms_hrtf_catalogue_entry* entry) {
    if (!c || !entry || !entry->id[0] || !finite(entry->features)) return MS_ERR_INVALID_ARGUMENT;
    ms_hrtf_catalogue_entry copy = *entry;
    copy.id[63] = copy.name[63] = copy.licence[63] = '\0';
    try {
        for (auto& e : c->entries)
            if (std::strcmp(e.id, copy.id) == 0) {
                e = copy;
                return MS_OK;
            }
        c->entries.push_back(copy);
        return MS_OK;
    } catch (const std::bad_alloc&) {
        return MS_ERR_OUT_OF_MEMORY;
    }
}

ms_status ms_hrtf_catalogue_add_set(ms_hrtf_catalogue* c, const char* id, const ms_hrtf* hrtf, const ms_hrtf_anthropometry* anthropometry) {
    if (!c || !id || !id[0] || !hrtf) return MS_ERR_INVALID_ARGUMENT;
    ms_hrtf_catalogue_entry e{};
    copyText(e.id, id);
    copyText(e.name, asSet(hrtf).name.c_str());
    copyText(e.licence, asSet(hrtf).licence.c_str());
    if (const ms_status status = ms_hrtf_compute_features(hrtf, &e.features); status != MS_OK) return status;
    if (anthropometry) e.anthropometry = *anthropometry;
    return ms_hrtf_catalogue_add(c, &e);
}

uint32_t ms_hrtf_catalogue_count(const ms_hrtf_catalogue* c) { return c ? static_cast<uint32_t>(c->entries.size()) : 0; }

ms_status ms_hrtf_catalogue_get(const ms_hrtf_catalogue* c, uint32_t index, ms_hrtf_catalogue_entry* entry) {
    if (!c || !entry) return MS_ERR_INVALID_ARGUMENT;
    if (index >= c->entries.size()) return MS_ERR_NOT_FOUND;
    *entry = c->entries[index];
    return MS_OK;
}

ms_status ms_hrtf_catalogue_find(const ms_hrtf_catalogue* c, const char* id, uint32_t* index) {
    if (!c || !id || !index) return MS_ERR_INVALID_ARGUMENT;
    for (std::size_t i = 0; i < c->entries.size(); ++i)
        if (std::strncmp(c->entries[i].id, id, 63) == 0) {
            *index = static_cast<uint32_t>(i);
            return MS_OK;
        }
    return MS_ERR_NOT_FOUND;
}

float ms_hrtf_catalogue_distance(const ms_hrtf_catalogue* c, uint32_t a, uint32_t b) {
    if (!c || a >= c->entries.size() || b >= c->entries.size()) return -1.0f;
    return ms_hrtf_features_distance(&c->entries[a].features, &c->entries[b].features);
}

ms_status ms_hrtf_catalogue_save(const ms_hrtf_catalogue* c, const char* path) {
    if (!c || !path) return MS_ERR_INVALID_ARGUMENT;
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return MS_ERR_BAD_FILE;
    const std::uint32_t header[4] = {kMagic, kVersion, static_cast<std::uint32_t>(c->entries.size()),
                                     static_cast<std::uint32_t>(sizeof(ms_hrtf_catalogue_entry))};
    bool ok = std::fwrite(header, sizeof header, 1, f) == 1;
    if (ok && !c->entries.empty())
        ok = std::fwrite(c->entries.data(), sizeof(ms_hrtf_catalogue_entry), c->entries.size(), f) == c->entries.size();
    ok = std::fclose(f) == 0 && ok;
    return ok ? MS_OK : MS_ERR_BAD_FILE;
}

ms_status ms_hrtf_catalogue_load(const char* path, ms_hrtf_catalogue** catalogue) {
    if (!path || !catalogue) return MS_ERR_INVALID_ARGUMENT;
    *catalogue = nullptr;
    std::FILE* f = std::fopen(path, "rb");
    if (!f) return MS_ERR_NOT_FOUND;
    std::uint32_t header[4]{};
    ms_status status = MS_ERR_BAD_FILE;
    auto* c = new (std::nothrow) ms_hrtf_catalogue;
    if (!c) status = MS_ERR_OUT_OF_MEMORY;
    else if (std::fread(header, sizeof header, 1, f) == 1 && header[0] == kMagic && header[1] == kVersion &&
             header[3] == sizeof(ms_hrtf_catalogue_entry) && header[2] <= 1u << 20) {
        try {
            c->entries.resize(header[2]);
            if (std::fread(c->entries.data(), sizeof(ms_hrtf_catalogue_entry), header[2], f) == header[2] && std::fgetc(f) == EOF) {
                status = MS_OK;
                for (auto& e : c->entries) {
                    e.id[63] = e.name[63] = e.licence[63] = '\0';
                    if (!e.id[0] || !finite(e.features)) status = MS_ERR_BAD_FILE;
                }
            }
        } catch (const std::bad_alloc&) {
            status = MS_ERR_OUT_OF_MEMORY;
        }
    }
    std::fclose(f);
    if (status != MS_OK) {
        delete c;
        return status;
    }
    *catalogue = c;
    return MS_OK;
}

uint32_t ms_hrtf_catalogue_rank(const ms_hrtf_catalogue* c, const ms_hrtf_anthropometry* listener, uint32_t* order, float* distances,
                                uint32_t capacity) {
    if (!c || !order) return 0;
    const std::size_t n = c->entries.size();
    std::vector<float> d(n, -1.0f);
    if (listener)
        for (std::size_t i = 0; i < n; ++i) d[i] = ms_hrtf_anthropometry_distance(listener, &c->entries[i]);
    std::vector<uint32_t> index(n);
    std::iota(index.begin(), index.end(), 0u);
    std::stable_sort(index.begin(), index.end(), [&](uint32_t a, uint32_t b) {
        const bool ka = d[a] >= 0.0f, kb = d[b] >= 0.0f;
        if (ka != kb) return ka;
        return ka && d[a] < d[b];
    });
    const uint32_t written = static_cast<uint32_t>(std::min<std::size_t>(capacity, n));
    for (uint32_t i = 0; i < written; ++i) {
        order[i] = index[i];
        if (distances) distances[i] = d[index[i]];
    }
    return written;
}

uint32_t ms_hrtf_catalogue_shortlist(const ms_hrtf_catalogue* c, const ms_hrtf_anthropometry* listener, uint32_t pool, uint32_t count,
                                     uint32_t* indices) {
    if (!c || !indices || !count || c->entries.empty()) return 0;
    const uint32_t n = static_cast<uint32_t>(c->entries.size());
    if (pool == 0 || pool > n) pool = n;
    std::vector<uint32_t> ranked(n);
    ms_hrtf_catalogue_rank(c, listener, ranked.data(), nullptr, n);
    ranked.resize(pool);
    count = std::min(count, pool);
    std::vector<uint32_t> chosen{ranked[0]};
    std::vector<float> nearest(pool, std::numeric_limits<float>::max());
    while (chosen.size() < count) {
        const uint32_t last = chosen.back();
        std::size_t pick = 0;
        float far = -1.0f;
        for (std::size_t i = 0; i < pool; ++i) {
            nearest[i] = std::min(nearest[i], ms_hrtf_catalogue_distance(c, ranked[i], last));
            // Ties (identical heads) go to the closer anthropometry, which ranked order already gives.
            if (nearest[i] > far) {
                far = nearest[i];
                pick = i;
            }
        }
        if (far <= 0.0f) break;  // Only duplicates are left.
        chosen.push_back(ranked[pick]);
    }
    // Closest anthropometry first, so a host listing the field shows the likeliest heads at the top.
    std::vector<uint32_t> position(n, 0);
    for (uint32_t i = 0; i < pool; ++i) position[ranked[i]] = i;
    std::sort(chosen.begin(), chosen.end(), [&](uint32_t a, uint32_t b) { return position[a] < position[b]; });
    std::copy(chosen.begin(), chosen.end(), indices);
    return static_cast<uint32_t>(chosen.size());
}

}  // extern "C"
