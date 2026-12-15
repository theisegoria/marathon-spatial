// SPDX-License-Identifier: Apache-2.0
// Builds an HRTF catalogue (.mshcat) from SOFA files and cooked packs, or
// prints one.
//   hrtf_catalogue --out heads.mshcat [--anthropometry sizes.csv] [--sphere
//   0.08 ...] FILE.sofa|FILE.mshrtf ... hrtf_catalogue --list heads.mshcat
// A pack's id is its file name (as Marathon Spatial Studio finds packs); a SOFA
// file's is its name without the extension. The CSV has one head per line:
// id,head_width_m,head_depth_m,pinna_height_m, with empty or 0 fields unknown
// and '#' lines ignored. A SOFA file is read one at a time and released, so a
// database of hundreds of heads never sits in memory at once.
#include <algorithm>
#include <cfenv>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "marathon_spatial/marathon_spatial_hrtf_catalogue.h"

namespace {

std::string baseName(const std::string &path) {
    const auto slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool endsWith(const std::string &s, const char *suffix) {
    const std::size_t n = std::strlen(suffix);
    return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
}

std::map<std::string, ms_hrtf_anthropometry> readSizes(const char *path) {
    std::map<std::string, ms_hrtf_anthropometry> out;
    std::FILE *f = std::fopen(path, "r");
    if (!f) {
        std::fprintf(stderr, "cannot read %s\n", path);
        std::exit(1);
    }
    char line[512];
    while (std::fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        std::vector<std::string> fields(1);
        for (const char *p = line; *p && *p != '\n' && *p != '\r'; ++p) {
            if (*p == ',') fields.emplace_back();
            else fields.back() += *p;
        }
        if (fields[0].empty() || fields[0] == "id") continue;
        const auto value = [&](std::size_t i) {
            return i < fields.size() && !fields[i].empty() ? std::strtof(fields[i].c_str(), nullptr) : 0.0f;
        };
        out[fields[0]] = ms_hrtf_anthropometry{value(1), value(2), value(3)};
    }
    std::fclose(f);
    return out;
}

void list(const ms_hrtf_catalogue *c) {
    std::printf("%-28s %-26s %7s %7s  %s\n", "id", "name", "width", "itd90", "notches (Hz)");
    for (uint32_t i = 0; i < ms_hrtf_catalogue_count(c); ++i) {
        ms_hrtf_catalogue_entry e;
        ms_hrtf_catalogue_get(c, i, &e);
        std::printf("%-28s %-26.26s %7.4f %7.0f  %5.0f %5.0f %5.0f\n", e.id, e.name,
                    e.anthropometry.head_width_m > 0 ? e.anthropometry.head_width_m : e.features.estimated_head_width_m,
                    e.features.itd_us[6], e.features.notch_hz[0], e.features.notch_hz[1], e.features.notch_hz[2]);
    }
}

} // namespace

int main(int argc, char **argv) {
    std::setlocale(LC_ALL, "C");
    std::fesetround(FE_TONEAREST);
    std::string out, sizesPath, listPath;
    std::vector<std::string> inputs;
    std::vector<float> spheres;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--out" && i + 1 < argc) out = argv[++i];
        else if (a == "--anthropometry" && i + 1 < argc) sizesPath = argv[++i];
        else if (a == "--list" && i + 1 < argc) listPath = argv[++i];
        else if (a == "--sphere" && i + 1 < argc) spheres.push_back(std::strtof(argv[++i], nullptr));
        else inputs.push_back(a);
    }
    if (!listPath.empty()) {
        ms_hrtf_catalogue *c = nullptr;
        if (ms_hrtf_catalogue_load(listPath.c_str(), &c) != MS_OK) {
            std::fprintf(stderr, "%s is not a catalogue\n", listPath.c_str());
            return 1;
        }
        list(c);
        ms_hrtf_catalogue_destroy(c);
        return 0;
    }
    if (out.empty() || (inputs.empty() && spheres.empty())) {
        std::fprintf(stderr, "usage: hrtf_catalogue --out heads.mshcat [--anthropometry "
                             "sizes.csv] [--sphere R ...] FILE.sofa|FILE.mshrtf ...\n");
        return 2;
    }
    std::sort(inputs.begin(), inputs.end(), [](const auto &a, const auto &b) { return baseName(a) < baseName(b); });
    std::set<std::string> uniqueIDs;
    for (const auto &path : inputs) {
        auto id = baseName(path);
        if (endsWith(path, ".sofa")) id.resize(id.size() - 5);
        if (!uniqueIDs.insert(id).second) return std::fprintf(stderr, "duplicate catalogue id: %s\n", id.c_str()), 2;
    }
    for (float radius : spheres)
        if (!std::isfinite(radius) || radius <= 0) return 2;
    std::sort(spheres.begin(), spheres.end());
    const auto sizes = sizesPath.empty() ? std::map<std::string, ms_hrtf_anthropometry>{} : readSizes(sizesPath.c_str());
    ms_hrtf_catalogue *c = nullptr;
    ms_hrtf_catalogue_create(&c);
    int failed = 0;
    const auto add = [&](const std::string &id, ms_hrtf *h) {
        const auto found = sizes.find(id);
        if (ms_hrtf_catalogue_add_set(c, id.c_str(), h, found == sizes.end() ? nullptr : &found->second) != MS_OK) ++failed;
        ms_hrtf_release(h);
    };
    for (const float r : spheres) {
        ms_hrtf *h = nullptr;
        if (ms_hrtf_create_sphere(r, 48000.0f, &h) != MS_OK) {
            std::fprintf(stderr, "bad sphere radius %g\n", r);
            ++failed;
            continue;
        }
        char id[32];
        std::snprintf(id, sizeof id, "sphere:%.4f", r);
        add(id, h);
    }
    for (const auto &path : inputs) {
        ms_hrtf *h = nullptr;
        std::string id = baseName(path);
        ms_status status;
        if (endsWith(path, ".sofa")) {
            ms_hrtf_import_options o;
            ms_hrtf_import_options_default(&o);
            o.sample_rate = 48000.0f;
            status = ms_hrtf_import_sofa(path.c_str(), &o, &h);
            id = id.substr(0, id.size() - 5);
        } else {
            status = ms_hrtf_load(path.c_str(), 48000.0f, &h);
        }
        if (status != MS_OK) {
            std::fprintf(stderr, "skipped %s (status %d)\n", path.c_str(), int(status));
            ++failed;
            continue;
        }
        add(id, h);
    }
    const ms_status saved = ms_hrtf_catalogue_save(c, out.c_str());
    if (saved == MS_OK) list(c);
    else std::fprintf(stderr, "cannot write %s\n", out.c_str());
    ms_hrtf_catalogue_destroy(c);
    return saved != MS_OK ? 1 : failed ? 3 : 0;
}
