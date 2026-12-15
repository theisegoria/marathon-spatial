// SPDX-License-Identifier: Apache-2.0
// Cooks an HRTF set into a .mshrtf pack, from an AES69 SOFA file or from the
// flat form tools/vendor_hrtf.py writes.
//   hrtf_cook --sofa in.sofa --out out.mshrtf [--name N] [--licence L] [--rate
//   48000] [--taps 256] hrtf_cook --raw in.rawhrir --out out.mshrtf --name N
//   --licence L [--rate 48000] [--taps 256]
#include <algorithm>
#include <bit>
#include <cfenv>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

#include "hrtf/HrtfSet.hpp"

using namespace mspatial;

namespace {

// count, taps (uint32), rate, distance (float), then count * 3 floats (head
// frame), then count * 2 * taps floats.
std::unique_ptr<hrtf::RawHrirSet> readRaw(const char *path) {
    std::FILE *f = std::fopen(path, "rb");
    if (!f) return nullptr;
    std::uint32_t head[2];
    float meta[2];
    auto raw = std::make_unique<hrtf::RawHrirSet>();
    bool ok = std::fread(head, sizeof head, 1, f) == 1 && std::fread(meta, sizeof meta, 1, f) == 1;
    if (ok) {
        // The raw vendor format is explicitly little-endian; never silently
        // reinterpret it.
        if constexpr (std::endian::native != std::endian::little) ok = false;
        ok = ok && head[0] > 0 && head[0] <= 200000 && head[1] > 0 && head[1] <= 8192 && std::isfinite(meta[0]) && meta[0] >= 8000 &&
             meta[0] <= 384000 && std::isfinite(meta[1]) && meta[1] > 0;
        if (!ok) {
            std::fclose(f);
            return nullptr;
        }
        raw->taps = head[1];
        raw->sampleRate = meta[0];
        raw->distance = meta[1];
        raw->directions.resize(head[0]);
        for (auto &d : raw->directions) ok = ok && std::fread(&d, 12, 1, f) == 1;
        raw->samples.resize(static_cast<std::size_t>(head[0]) * 2 * head[1]);
        ok = ok && std::fread(raw->samples.data(), sizeof(float), raw->samples.size(), f) == raw->samples.size();
    }
    std::fclose(f);
    return ok ? std::move(raw) : nullptr;
}

// Canonical ordering keeps the entire L/R impulse pair attached to its
// direction. No sample quantization: the acoustic data is preserved exactly.
bool canonicalize(hrtf::RawHrirSet &raw) {
    const auto count = raw.directions.size();
    if (raw.samples.size() != count * 2 * raw.taps) return false;
    for (const auto &d : raw.directions)
        if (!std::isfinite(d.x) || !std::isfinite(d.y) || !std::isfinite(d.z)) return false;
    for (float x : raw.samples)
        if (!std::isfinite(x)) return false;
    if (!raw.delays.empty() && raw.delays.size() != count * 2) return false;
    for (float delay : raw.delays)
        if (!std::isfinite(delay)) return false;
    std::vector<size_t> order(count);
    std::iota(order.begin(), order.end(), 0);
    const auto less = [&](size_t a, size_t b) {
        const auto &x = raw.directions[a];
        const auto &y = raw.directions[b];
        if (x.x != y.x) return x.x < y.x;
        if (x.y != y.y) return x.y < y.y;
        if (x.z != y.z) return x.z < y.z;
        if (!raw.delays.empty()) {
            if (raw.delays[a * 2] != raw.delays[b * 2]) return raw.delays[a * 2] < raw.delays[b * 2];
            if (raw.delays[a * 2 + 1] != raw.delays[b * 2 + 1]) return raw.delays[a * 2 + 1] < raw.delays[b * 2 + 1];
        }
        // Duplicate directions are ordered by their full response, not discovery
        // order.
        const auto n = size_t(2) * raw.taps;
        return std::lexicographical_compare(raw.samples.begin() + a * n, raw.samples.begin() + (a + 1) * n, raw.samples.begin() + b * n,
                                            raw.samples.begin() + (b + 1) * n);
    };
    std::stable_sort(order.begin(), order.end(), less);
    auto directions = raw.directions;
    auto samples = raw.samples;
    auto delays = raw.delays;
    if (!delays.empty() && delays.size() != count * 2) return false;
    for (size_t i = 0; i < count; ++i) {
        raw.directions[i] = directions[order[i]];
        if (!delays.empty()) {
            raw.delays[i * 2] = delays[order[i] * 2];
            raw.delays[i * 2 + 1] = delays[order[i] * 2 + 1];
        }
        std::copy_n(samples.begin() + order[i] * 2 * raw.taps, size_t(2) * raw.taps, raw.samples.begin() + i * 2 * raw.taps);
    }
    return true;
}
} // namespace

int main(int argc, char **argv) {
    std::setlocale(LC_ALL, "C");
    std::fesetround(FE_TONEAREST);
    if (argc % 2 != 1) return std::fprintf(stderr, "options require values\n"), 2;
    std::string sofa, rawPath, out, name, licence;
    hrtf::BuildOptions options;
    options.sampleRate = 48000.0f;
    options.taps = 256;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string key = argv[i];
        if (key == "--sofa") sofa = argv[i + 1];
        else if (key == "--raw") rawPath = argv[i + 1];
        else if (key == "--radius-fit") {
            const std::string fit = argv[i + 1];
            if (fit != "robust" && fit != "legacy") return std::fprintf(stderr, "expected --radius-fit robust|legacy\n"), 2;
            options.robustHeadRadiusFit = fit == "robust";
        }
        else if (key == "--out") out = argv[i + 1];
        else if (key == "--name") name = argv[i + 1];
        else if (key == "--licence") licence = argv[i + 1];
        else if (key == "--rate") options.sampleRate = std::stof(argv[i + 1]);
        else if (key == "--taps") options.taps = static_cast<std::uint32_t>(std::stoul(argv[i + 1]));
        else return std::fprintf(stderr, "unknown option %s\n", key.c_str()), 2;
    }
    if (out.empty() || sofa.empty() == rawPath.empty()) return std::fprintf(stderr, "need --out and one of --sofa, --raw\n"), 2;
    std::unique_ptr<hrtf::RawHrirSet> raw;
    if (!sofa.empty()) {
        ms_status status;
        raw = hrtf::readSofa(sofa.c_str(), status);
    } else {
        raw = readRaw(rawPath.c_str());
    }
    if (!raw) return std::fprintf(stderr, "cannot read input\n"), 1;
    if (!name.empty()) raw->name = name;
    if (!licence.empty()) raw->licence = licence;
    if (!canonicalize(*raw)) return std::fprintf(stderr, "invalid or nonfinite input\n"), 1;
    const auto set = hrtf::buildSet(*raw, options);
    if (!set) return std::fprintf(stderr, "cannot build set\n"), 1;
    const ms_status status = hrtf::saveSet(*set, out.c_str());
    std::printf("%s: %u directions, %u taps, %.0f Hz, head radius %.4f m, "
                "distance %.2f m, largest onset delay %.1f samples\n",
                out.c_str(), set->directions, set->taps, static_cast<double>(set->sampleRate), static_cast<double>(set->headRadius),
                static_cast<double>(set->distance), static_cast<double>(set->maxDelay));
    return status == MS_OK ? 0 : 1;
}
