// SPDX-License-Identifier: Apache-2.0
// Headphone equalisation: the parser and the engine's control side. See marathon_spatial_eq.h.
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

#include "Engine.hpp"
#include "marathon_spatial/marathon_spatial_eq.h"

namespace {

// The number after a keyword on a line ("Fc 105 Hz", "Gain -2.3 dB", "Q 0.70", "Preamp: -6.2 dB"); NAN when absent.
float after(const std::string& line, const char* key) {
    const auto at = line.find(key);
    if (at == std::string::npos) return NAN;
    const char* p = line.c_str() + at + std::strlen(key);
    while (*p == ' ' || *p == ':' || *p == '\t') ++p;
    char* end = nullptr;
    const float v = std::strtof(p, &end);
    return end == p ? NAN : v;
}

bool word(const std::string& line, const char* w) {
    const std::size_t n = std::strlen(w);
    for (std::size_t at = line.find(w); at != std::string::npos; at = line.find(w, at + 1)) {
        const bool left = at == 0 || line[at - 1] == ' ' || line[at - 1] == '\t' || line[at - 1] == ':';
        const bool right = at + n >= line.size() || line[at + n] == ' ' || line[at + n] == '\t';
        if (left && right) return true;
    }
    return false;
}

}  // namespace

extern "C" ms_status ms_output_eq_parse(const char* text, ms_output_eq* eq) {
    if (!text || !eq) return MS_ERR_INVALID_ARGUMENT;
    *eq = ms_output_eq{};
    bool any = false, over = false;
    const char* p = text;
    while (*p) {
        const char* e = std::strchr(p, '\n');
        std::string line(p, e ? static_cast<std::size_t>(e - p) : std::strlen(p));
        p = e ? e + 1 : p + line.size();
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("Preamp", 0) == 0) {
            const float v = after(line, "Preamp");
            if (std::isfinite(v)) { eq->preamp_db = v; any = true; }
            continue;
        }
        if (line.rfind("Filter", 0) != 0 || !word(line, "ON")) continue;
        ms_eq_filter f{};
        if (word(line, "PK") || word(line, "PEQ")) f.type = MS_EQ_PEAK;
        else if (word(line, "LSC") || word(line, "LS")) f.type = MS_EQ_LOW_SHELF;
        else if (word(line, "HSC") || word(line, "HS")) f.type = MS_EQ_HIGH_SHELF;
        else if (word(line, "LP") || word(line, "LPQ")) f.type = MS_EQ_LOW_PASS;
        else if (word(line, "HP") || word(line, "HPQ")) f.type = MS_EQ_HIGH_PASS;
        else continue;
        f.hz = after(line, "Fc");
        f.gain_db = after(line, "Gain");
        f.q = after(line, " Q");
        if (!std::isfinite(f.hz)) continue;
        if (!std::isfinite(f.gain_db)) f.gain_db = 0.0f;
        if (!std::isfinite(f.q)) f.q = 0.707f;
        if (eq->count == MS_MAX_OUTPUT_EQ) { over = true; continue; }
        eq->filters[eq->count++] = f;
        any = true;
    }
    if (!any) return MS_ERR_BAD_FILE;
    return over ? MS_ERR_LIMIT_REACHED : MS_OK;
}

extern "C" ms_status ms_engine_set_output_eq(ms_engine* engine, const ms_output_eq* eq) {
    if (!engine) return MS_ERR_INVALID_ARGUMENT;
    ms_engine& e = *engine;
    if (eq && e.target.load() > MS_PROFILE_HEADPHONES) return MS_ERR_UNSUPPORTED;
    mspatial::core::OutputEqDesign design{};
    if (eq) {
        if (eq->count > MS_MAX_OUTPUT_EQ || !std::isfinite(eq->preamp_db) || std::fabs(eq->preamp_db) > 24.0f) return MS_ERR_INVALID_ARGUMENT;
        for (uint32_t i = 0; i < eq->count; ++i) {
            const ms_eq_filter& f = eq->filters[i];
            if (!(f.hz >= 20.0f && f.hz <= 0.45f * e.rate) || !(std::fabs(f.gain_db) <= 24.0f) || !(f.q >= 0.1f && f.q <= 20.0f)) return MS_ERR_INVALID_ARGUMENT;
            using namespace mspatial::core;
            switch (f.type) {
                case MS_EQ_PEAK: design.stages[i] = designPeak(f.hz, f.q, f.gain_db, e.rate); break;
                case MS_EQ_LOW_SHELF: design.stages[i] = designLowShelf(f.hz, f.gain_db, e.rate); break;
                case MS_EQ_HIGH_SHELF: design.stages[i] = designHighShelf(f.hz, f.gain_db, e.rate); break;
                case MS_EQ_LOW_PASS: design.stages[i] = designLowpass(f.hz, f.q, e.rate); break;
                case MS_EQ_HIGH_PASS: design.stages[i] = designHighpass(f.hz, f.q, e.rate); break;
                default: return MS_ERR_INVALID_ARGUMENT;
            }
        }
        design.count = eq->count;
        design.gain = std::pow(10.0f, eq->preamp_db / 20.0f);
        design.on = true;
    }
    // A sequence lock, as for any parameter the render side reads without waiting.
    const uint32_t start = e.outputEqSequence.load(std::memory_order_relaxed);
    e.outputEqSequence.store(start + 1, std::memory_order_release);
    e.outputEqPending = design;
    e.outputEqSequence.store(start + 2, std::memory_order_release);
    return MS_OK;
}
