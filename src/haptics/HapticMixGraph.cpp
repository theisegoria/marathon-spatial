// Marathon Spatial haptic mix: bus graph, sidechain ducks, snapshots, reports; output-aware bass handoff; accessibility.
// See include/marathon_spatial/marathon_spatial_haptic_mix.h. Standard C++ only.
#include "marathon_spatial/marathon_spatial_haptic_mix.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace {
constexpr double kPi = 3.14159265358979323846;
bool finite(float x) { return std::isfinite(x); }
bool time_ok(float s) { return finite(s) && s >= 0 && s <= 60; }
float clamp01(float x) { return finite(x) ? std::clamp(x, 0.f, 1.f) : 0.f; }
float level_ok(float db) { return finite(db) ? std::max(db, MS_HAPTIC_MIX_SILENT_DB) : MS_HAPTIC_MIX_SILENT_DB; }
void set_name(char* dst, const char* src) {
    std::memset(dst, 0, MS_HAPTIC_MIX_NAME);
    std::strncpy(dst, src, MS_HAPTIC_MIX_NAME - 1);
}
bool same_name(const char* a, const char* b) { return std::strncmp(a, b, MS_HAPTIC_MIX_NAME) == 0; }
}  // namespace

struct ms_haptic_mix {
    ms_haptic_mix_graph graph{};
    float activity[MS_HAPTIC_MIX_MAX_BUSES]{};
    float external[MS_HAPTIC_MIX_MAX_EXTERNAL]{};
    float engagement[MS_HAPTIC_MIX_MAX_DUCKS]{};
    float hold_left[MS_HAPTIC_MIX_MAX_DUCKS]{};
    float priority_engagement[MS_HAPTIC_MIX_MAX_BUSES]{};
    float weight[MS_HAPTIC_MIX_MAX_SNAPSHOTS]{};
    float follow_weight[MS_HAPTIC_MIX_MAX_SNAPSHOTS]{};
    bool active[MS_HAPTIC_MIX_MAX_SNAPSHOTS]{};
    bool follow[MS_HAPTIC_MIX_MAX_SNAPSHOTS]{};
    ms_haptic_mix_state state{};

    void rest() {
        std::fill(std::begin(activity), std::end(activity), MS_HAPTIC_MIX_SILENT_DB);
        std::fill(std::begin(external), std::end(external), MS_HAPTIC_MIX_SILENT_DB);
        std::fill(std::begin(engagement), std::end(engagement), 0.f);
        std::fill(std::begin(hold_left), std::end(hold_left), 0.f);
        std::fill(std::begin(priority_engagement), std::end(priority_engagement), 0.f);
        std::fill(std::begin(weight), std::end(weight), 0.f);
        std::fill(std::begin(follow_weight), std::end(follow_weight), 0.f);
        std::fill(std::begin(active), std::end(active), false);
        std::fill(std::begin(follow), std::end(follow), false);
        compute(0.f);
    }
    void compute(float t);
};

extern "C" {

void ms_haptic_mix_graph_default(ms_haptic_mix_graph* g) {
    if (!g) return;
    std::memset(g, 0, sizeof *g);
    static const char* names[] = {"cues", "weapons", "impacts", "contacts", "ambience", "interface"};
    static const uint32_t priority[] = {250, 200, 180, 100, 40, 120};
    g->bus_count = MS_HAPTIC_DEFAULT_BUS_COUNT;
    for (uint32_t b = 0; b < g->bus_count; ++b) {
        set_name(g->buses[b].name, names[b]);
        g->buses[b].priority = priority[b];
    }
    const uint32_t ambience = 1u << MS_HAPTIC_BUS_AMBIENCE, contacts = 1u << MS_HAPTIC_BUS_CONTACTS;
    auto duck = [&](uint32_t source, uint32_t target, float depth, float attack, float hold, float release) {
        ms_haptic_duck_rule& r = g->ducks[g->duck_count++];
        r.source_kind = MS_HAPTIC_SIDECHAIN_BUS;
        r.source = source;
        r.targets = target;
        r.threshold_db = -40;
        r.depth_db = depth;
        r.attack_s = attack;
        r.hold_s = hold;
        r.release_s = release;
    };
    duck(MS_HAPTIC_BUS_CUES, ambience, -9, .005f, .06f, .25f);
    duck(MS_HAPTIC_BUS_CUES, contacts, -4, .005f, .06f, .25f);
    duck(MS_HAPTIC_BUS_WEAPONS, ambience, -6, .005f, .03f, .18f);
    duck(MS_HAPTIC_BUS_WEAPONS, contacts, -3, .005f, .03f, .18f);
    duck(MS_HAPTIC_BUS_IMPACTS, ambience, -6, .005f, .03f, .18f);
    duck(MS_HAPTIC_BUS_IMPACTS, contacts, -3, .005f, .03f, .18f);
    for (uint32_t b : {uint32_t(MS_HAPTIC_BUS_CUES), uint32_t(MS_HAPTIC_BUS_WEAPONS), uint32_t(MS_HAPTIC_BUS_IMPACTS)}) {
        ms_haptic_report_link& l = g->reports[g->report_count++];
        l.bus = b;
        l.output = 0;
        l.threshold_db = -12;
        l.offset_db = 0;
    }
    g->priority_duck_db = 0;
    g->priority_threshold_db = -40;
    g->priority_attack_s = .005f;
    g->priority_release_s = .2f;
}

ms_status ms_haptic_mix_graph_validate(const ms_haptic_mix_graph* g) {
    if (!g || g->bus_count == 0 || g->bus_count > MS_HAPTIC_MIX_MAX_BUSES || g->duck_count > MS_HAPTIC_MIX_MAX_DUCKS ||
        g->snapshot_count > MS_HAPTIC_MIX_MAX_SNAPSHOTS || g->report_count > MS_HAPTIC_MIX_MAX_REPORTS)
        return MS_ERR_INVALID_ARGUMENT;
    const uint32_t all = g->bus_count == 32 ? ~0u : (1u << g->bus_count) - 1u;
    for (uint32_t b = 0; b < g->bus_count; ++b)
        if (!finite(g->buses[b].volume_db) || g->buses[b].volume_db > 12) return MS_ERR_INVALID_ARGUMENT;
    for (uint32_t i = 0; i < g->duck_count; ++i) {
        const ms_haptic_duck_rule& r = g->ducks[i];
        if (r.source_kind > MS_HAPTIC_SIDECHAIN_EXTERNAL) return MS_ERR_INVALID_ARGUMENT;
        if (r.source >= (r.source_kind == MS_HAPTIC_SIDECHAIN_BUS ? g->bus_count : MS_HAPTIC_MIX_MAX_EXTERNAL)) return MS_ERR_INVALID_ARGUMENT;
        if ((r.targets & ~all) != 0 || !finite(r.threshold_db) || !finite(r.depth_db) || r.depth_db > 0 || r.depth_db < -60 ||
            !time_ok(r.attack_s) || !time_ok(r.hold_s) || !time_ok(r.release_s))
            return MS_ERR_INVALID_ARGUMENT;
    }
    for (uint32_t s = 0; s < g->snapshot_count; ++s) {
        const ms_haptic_snapshot& n = g->snapshots[s];
        if (!time_ok(n.fade_in_s) || !time_ok(n.fade_out_s)) return MS_ERR_INVALID_ARGUMENT;
        for (uint32_t b = 0; b < MS_HAPTIC_MIX_MAX_BUSES; ++b)
            if (!finite(n.bus_offset_db[b]) || n.bus_offset_db[b] < -60 || n.bus_offset_db[b] > 12) return MS_ERR_INVALID_ARGUMENT;
    }
    for (uint32_t i = 0; i < g->report_count; ++i) {
        const ms_haptic_report_link& l = g->reports[i];
        if (l.bus >= g->bus_count || l.output >= MS_HAPTIC_MIX_MAX_REPORTS || !finite(l.threshold_db) || !finite(l.offset_db))
            return MS_ERR_INVALID_ARGUMENT;
    }
    if (!finite(g->priority_duck_db) || g->priority_duck_db > 0 || g->priority_duck_db < -60 || !finite(g->priority_threshold_db) ||
        !time_ok(g->priority_attack_s) || !time_ok(g->priority_release_s))
        return MS_ERR_INVALID_ARGUMENT;
    return MS_OK;
}

ms_status ms_haptic_mix_create(const ms_haptic_mix_graph* graph, ms_haptic_mix** out) {
    if (!out) return MS_ERR_INVALID_ARGUMENT;
    *out = nullptr;
    if (ms_haptic_mix_graph_validate(graph) != MS_OK) return MS_ERR_INVALID_ARGUMENT;
    auto* m = new (std::nothrow) ms_haptic_mix;
    if (!m) return MS_ERR_OUT_OF_MEMORY;
    m->graph = *graph;
    m->rest();
    *out = m;
    return MS_OK;
}
void ms_haptic_mix_destroy(ms_haptic_mix* mix) { delete mix; }
ms_status ms_haptic_mix_set_graph(ms_haptic_mix* mix, const ms_haptic_mix_graph* graph) {
    if (!mix || ms_haptic_mix_graph_validate(graph) != MS_OK) return MS_ERR_INVALID_ARGUMENT;
    mix->graph = *graph;
    mix->rest();
    return MS_OK;
}
const ms_haptic_mix_graph* ms_haptic_mix_get_graph(const ms_haptic_mix* mix) { return mix ? &mix->graph : nullptr; }
ms_status ms_haptic_mix_set_bus_volume(ms_haptic_mix* mix, uint32_t bus, float db) {
    if (!mix || bus >= mix->graph.bus_count || !finite(db)) return MS_ERR_INVALID_ARGUMENT;
    mix->graph.buses[bus].volume_db = std::min(db, 12.f);
    return MS_OK;
}
ms_status ms_haptic_mix_set_bus_activity(ms_haptic_mix* mix, uint32_t bus, float db) {
    if (!mix || bus >= mix->graph.bus_count) return MS_ERR_INVALID_ARGUMENT;
    mix->activity[bus] = level_ok(db);
    return MS_OK;
}
ms_status ms_haptic_mix_set_external_activity(ms_haptic_mix* mix, uint32_t index, float db) {
    if (!mix || index >= MS_HAPTIC_MIX_MAX_EXTERNAL) return MS_ERR_INVALID_ARGUMENT;
    mix->external[index] = level_ok(db);
    return MS_OK;
}
int32_t ms_haptic_mix_find_bus(const ms_haptic_mix* mix, const char* name) {
    if (!mix || !name) return -1;
    for (uint32_t b = 0; b < mix->graph.bus_count; ++b)
        if (same_name(mix->graph.buses[b].name, name)) return int32_t(b);
    return -1;
}
int32_t ms_haptic_mix_find_snapshot(const ms_haptic_mix* mix, const char* name) {
    if (!mix || !name) return -1;
    for (uint32_t s = 0; s < mix->graph.snapshot_count; ++s)
        if (same_name(mix->graph.snapshots[s].name, name)) return int32_t(s);
    return -1;
}
ms_status ms_haptic_mix_activate(ms_haptic_mix* mix, uint32_t snapshot, uint32_t active) {
    if (!mix || snapshot >= mix->graph.snapshot_count) return MS_ERR_INVALID_ARGUMENT;
    if (mix->follow[snapshot]) mix->weight[snapshot] = mix->follow_weight[snapshot];  // fades start from where the host left it
    mix->follow[snapshot] = false;
    mix->active[snapshot] = active != 0;
    return MS_OK;
}
ms_status ms_haptic_mix_set_snapshot_weight(ms_haptic_mix* mix, uint32_t snapshot, float weight) {
    if (!mix || snapshot >= mix->graph.snapshot_count || !finite(weight)) return MS_ERR_INVALID_ARGUMENT;
    mix->follow[snapshot] = true;
    mix->follow_weight[snapshot] = clamp01(weight);
    return MS_OK;
}
ms_status ms_haptic_mix_update(ms_haptic_mix* mix, float dt, ms_haptic_mix_state* out) {
    if (!mix || !finite(dt) || dt < 0 || dt > 1) return MS_ERR_INVALID_ARGUMENT;
    mix->compute(dt);
    if (out) *out = mix->state;
    return MS_OK;
}
void ms_haptic_mix_get_state(const ms_haptic_mix* mix, ms_haptic_mix_state* out) {
    if (mix && out) *out = mix->state;
}
void ms_haptic_mix_reset(ms_haptic_mix* mix) {
    if (mix) mix->rest();
}

}  // extern "C"

void ms_haptic_mix::compute(float t) {
    const ms_haptic_mix_graph& g = graph;
    ms_haptic_mix_state s{};
    auto ramp = [t](float& e, bool on, float attack, float release) {
        if (on) e = attack > 0 ? std::min(1.f, e + t / attack) : 1.f;
        else e = release > 0 ? std::max(0.f, e - t / release) : 0.f;
    };
    for (uint32_t i = 0; i < g.duck_count; ++i) {
        const ms_haptic_duck_rule& r = g.ducks[i];
        const bool bus = r.source_kind == MS_HAPTIC_SIDECHAIN_BUS;
        const float level = bus ? activity[r.source] : external[r.source];
        const bool muted = bus && g.buses[r.source].muted;  // a muted bus ducks nothing
        const bool on = !muted && level >= r.threshold_db;
        float& e = engagement[i];
        if (on) {
            hold_left[i] = r.hold_s;
            ramp(e, true, r.attack_s, r.release_s);
        } else if (hold_left[i] > 0) {
            hold_left[i] = std::max(0.f, hold_left[i] - t);
        } else {
            ramp(e, false, r.attack_s, r.release_s);
        }
        s.duck_engagement[i] = e;
        for (uint32_t b = 0; b < g.bus_count; ++b)
            if ((r.targets >> b & 1u) && !(bus && b == r.source)) s.duck_db[b] = std::min(s.duck_db[b], r.depth_db * e);
    }
    if (g.priority_duck_db < 0)
        for (uint32_t a = 0; a < g.bus_count; ++a) {
            float& e = priority_engagement[a];
            ramp(e, !g.buses[a].muted && activity[a] >= g.priority_threshold_db, g.priority_attack_s, g.priority_release_s);
            if (e > 0)
                for (uint32_t b = 0; b < g.bus_count; ++b)
                    if (g.buses[b].priority < g.buses[a].priority) s.duck_db[b] = std::min(s.duck_db[b], g.priority_duck_db * e);
        }
    for (uint32_t i = 0; i < g.snapshot_count; ++i) {
        const ms_haptic_snapshot& n = g.snapshots[i];
        float& w = weight[i];
        if (follow[i]) w = follow_weight[i];
        else ramp(w, active[i], n.fade_in_s, n.fade_out_s);
        s.snapshot_weight[i] = w;
        if (w > 0)
            for (uint32_t b = 0; b < g.bus_count; ++b) s.snapshot_db[b] += n.bus_offset_db[b] * w;
    }
    for (uint32_t b = 0; b < g.bus_count; ++b) {
        const float db = std::clamp(g.buses[b].volume_db + s.snapshot_db[b] + s.duck_db[b], -96.f, 12.f);
        s.bus_db[b] = db;
        s.bus_gain[b] = (g.buses[b].muted || db <= -96.f) ? 0.f : std::pow(10.f, db / 20.f);
    }
    for (uint32_t o = 0; o < MS_HAPTIC_MIX_MAX_REPORTS; ++o) s.report_db[o] = MS_HAPTIC_MIX_SILENT_DB;
    for (uint32_t i = 0; i < g.report_count; ++i) {
        const ms_haptic_report_link& l = g.reports[i];
        if (g.buses[l.bus].muted || activity[l.bus] < l.threshold_db) continue;
        s.report_db[l.output] = std::max(s.report_db[l.output], activity[l.bus] + l.offset_db);
    }
    state = s;
}

// ---- Bass handoff --------------------------------------------------------------------------------------------------------
extern "C" {

void ms_haptic_bass_params_default(ms_haptic_bass_params* p) {
    if (!p) return;
    p->felt_low_hz = 30;
    p->felt_high_hz = 120;
    p->headphone_low_gain = 1;
    p->sub_low_gain = .3f;
    p->high_gain = 1;
    p->assumed_builtin_cutoff_hz = 160;
    p->assumed_external_cutoff_hz = 90;
    p->min_split_hz = 60;
    p->max_split_hz = 200;
    p->sub_reach_hz = 25;
}

ms_status ms_haptic_bass_handoff(const ms_haptic_output_desc* o, const ms_haptic_bass_params* params, ms_haptic_band_gains* out) {
    if (!o || !out) return MS_ERR_INVALID_ARGUMENT;
    ms_haptic_bass_params p;
    if (params) p = *params;
    else ms_haptic_bass_params_default(&p);
    if (!(p.felt_low_hz > 0 && p.felt_high_hz > p.felt_low_hz && p.min_split_hz >= 20 && p.max_split_hz >= p.min_split_hz) ||
        !(p.headphone_low_gain >= 0 && p.headphone_low_gain <= 2 && p.sub_low_gain >= 0 && p.sub_low_gain <= 1 && p.high_gain >= 0 &&
          p.high_gain <= 2) ||
        !(p.assumed_builtin_cutoff_hz > 0 && p.assumed_external_cutoff_hz > 0 && p.sub_reach_hz > 0))
        return MS_ERR_INVALID_ARGUMENT;
    for (float hz : {o->measured_cutoff_hz, o->virtual_bass_cutoff_hz, o->sub_crossover_hz})
        if (!finite(hz) || hz < 0 || hz > 2000) return MS_ERR_INVALID_ARGUMENT;
    const auto missing = [&](float cutoff) {
        return std::clamp(float(std::log(cutoff / p.felt_low_hz) / std::log(p.felt_high_hz / p.felt_low_hz)), 0.f, 1.f);
    };
    const auto split = [&](float hz) { return std::clamp(hz, p.min_split_hz, p.max_split_hz); };
    ms_haptic_band_gains g{};
    switch (o->kind) {
    case MS_HAPTIC_OUTPUT_UNKNOWN:
        g = {split(p.felt_high_hz), 1.f, 1.f, 0.f, 0.f, MS_HAPTIC_CUTOFF_NONE};
        break;
    case MS_HAPTIC_OUTPUT_HEADPHONES:
        g = {split(p.felt_high_hz), p.headphone_low_gain, p.high_gain, 0.f, 1.f, MS_HAPTIC_CUTOFF_NONE};
        break;
    case MS_HAPTIC_OUTPUT_STEREO_SPEAKERS: {
        float fc;
        uint32_t source;
        if (o->measured_cutoff_hz > 0) fc = o->measured_cutoff_hz, source = MS_HAPTIC_CUTOFF_MEASURED;
        else if (o->virtual_bass_cutoff_hz > 0) fc = o->virtual_bass_cutoff_hz, source = MS_HAPTIC_CUTOFF_VIRTUAL_BASS;
        else fc = o->built_in ? p.assumed_builtin_cutoff_hz : p.assumed_external_cutoff_hz, source = MS_HAPTIC_CUTOFF_ASSUMED;
        const float m = missing(fc);
        g = {split(fc), p.sub_low_gain + (1 - p.sub_low_gain) * m, p.high_gain, fc, m, source};
        break;
    }
    case MS_HAPTIC_OUTPUT_SPEAKERS_WITH_SUB: {
        const float m = missing(p.sub_reach_hz);
        g = {split(o->sub_crossover_hz > 0 ? o->sub_crossover_hz : 80.f), p.sub_low_gain + (1 - p.sub_low_gain) * m, p.high_gain,
             p.sub_reach_hz, m, MS_HAPTIC_CUTOFF_SUBWOOFER};
        break;
    }
    default:
        return MS_ERR_INVALID_ARGUMENT;
    }
    *out = g;
    return MS_OK;
}

ms_status ms_haptic_speaker_low_cutoff(const ms_speaker_cal_result* r, float drop_db, float* cutoff_hz) {
    if (!r || !cutoff_hz) return MS_ERR_INVALID_ARGUMENT;
    if (drop_db == 0) drop_db = 6;
    if (!finite(drop_db) || drop_db < 0) return MS_ERR_INVALID_ARGUMENT;
    if (r->channels < 2) return MS_ERR_NOT_FOUND;
    float level[MS_SPEAKER_CAL_GRID];
    double reference = 0;
    int count = 0, top = -1;
    for (uint32_t i = 0; i < MS_SPEAKER_CAL_GRID; ++i) {
        level[i] = .5f * (r->system_db[0][i] + r->system_db[1][i]);
        if (!finite(level[i]) || !finite(r->grid_hz[i])) return MS_ERR_NOT_FOUND;
        if (r->grid_hz[i] >= 200 && r->grid_hz[i] <= 2000) reference += level[i], ++count;
        if (r->grid_hz[i] <= 200) top = int(i);
    }
    if (count == 0 || top < 0) return MS_ERR_NOT_FOUND;
    const float floor = float(reference / count) - drop_db;
    for (int i = top; i > 0; --i)
        if (level[i - 1] < floor) {
            // Between grid i-1 (below the floor) and i (above), in log frequency.
            const float k = (level[i] - floor) / std::max(1e-6f, level[i] - level[i - 1]);
            *cutoff_hz = float(r->grid_hz[i] * std::pow(double(r->grid_hz[i - 1]) / r->grid_hz[i], double(std::clamp(k, 0.f, 1.f))));
            return MS_OK;
        }
    *cutoff_hz = r->grid_hz[0];
    return MS_OK;
}

}  // extern "C"

// ---- Two-band gain stage -------------------------------------------------------------------------------------------------
namespace {
// Topology-preserving-transform state-variable filter (Zavalishin), Butterworth Q: stays well-behaved while its cut-off moves, so
// the split can glide sample by sample. Low and high outputs of one stage; two stages in cascade make Linkwitz-Riley 4th order.
struct Svf {
    double ic1{}, ic2{};
    void run(double x, double a1, double a2, double a3, double k, double& low, double& high) {
        const double v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2 * v1 - ic1;
        ic2 = 2 * v2 - ic2;
        low = v2;
        high = x - k * v1 - v2;
    }
};
bool gains_ok(const ms_haptic_band_gains* g, float rate) {
    return g && finite(g->low_gain) && finite(g->high_gain) && g->low_gain >= 0 && g->low_gain <= 4 && g->high_gain >= 0 &&
           g->high_gain <= 4 && finite(g->split_hz) && g->split_hz >= 20 && g->split_hz <= .45f * rate;
}
}  // namespace

struct ms_haptic_bands {
    double rate{}, ramp_frames{};
    double low{1}, high{1}, log_split{}, to_low{1}, to_high{1}, to_log_split{};
    double from_low{1}, from_high{1}, from_log_split{};
    uint32_t ramp_left{}, ramp_length{};
    double a1{}, a2{}, a3{}, k{std::sqrt(2.0)};
    Svf first[2], lower[2], upper[2];  // per channel: the split, then a second low stage and a second high stage
    void design() {
        const double g = std::tan(kPi * std::exp(log_split) / rate);
        a1 = 1 / (1 + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }
};

extern "C" {

ms_status ms_haptic_bands_create(float rate, const ms_haptic_band_gains* initial, float ramp_s, ms_haptic_bands** out) {
    if (!out) return MS_ERR_INVALID_ARGUMENT;
    *out = nullptr;
    if (!finite(rate) || rate < 1000 || rate > 384000) return MS_ERR_INVALID_ARGUMENT;
    if (ramp_s == 0) ramp_s = .05f;
    if (!finite(ramp_s) || ramp_s < .001f || ramp_s > 2) return MS_ERR_INVALID_ARGUMENT;
    ms_haptic_band_gains unity{100.f, 1.f, 1.f, 0.f, 0.f, MS_HAPTIC_CUTOFF_NONE};
    if (!initial) initial = &unity;
    if (!gains_ok(initial, rate)) return MS_ERR_INVALID_ARGUMENT;
    auto* b = new (std::nothrow) ms_haptic_bands;
    if (!b) return MS_ERR_OUT_OF_MEMORY;
    b->rate = rate;
    b->ramp_frames = std::max(1.0, double(ramp_s) * rate);
    ms_haptic_bands_set_now(b, initial);
    *out = b;
    return MS_OK;
}
void ms_haptic_bands_destroy(ms_haptic_bands* b) { delete b; }
ms_status ms_haptic_bands_set(ms_haptic_bands* b, const ms_haptic_band_gains* g) {
    if (!b || !gains_ok(g, float(b->rate))) return MS_ERR_INVALID_ARGUMENT;
    b->to_low = g->low_gain;
    b->to_high = g->high_gain;
    b->to_log_split = std::log(double(g->split_hz));
    b->from_low = b->low;
    b->from_high = b->high;
    b->from_log_split = b->log_split;
    b->ramp_length = b->ramp_left = uint32_t(b->ramp_frames);
    return MS_OK;
}
ms_status ms_haptic_bands_set_now(ms_haptic_bands* b, const ms_haptic_band_gains* g) {
    if (!b || !gains_ok(g, float(b->rate))) return MS_ERR_INVALID_ARGUMENT;
    b->low = b->to_low = g->low_gain;
    b->high = b->to_high = g->high_gain;
    b->log_split = b->to_log_split = std::log(double(g->split_hz));
    b->ramp_left = 0;
    b->design();
    return MS_OK;
}
uint32_t ms_haptic_bands_active(const ms_haptic_bands* b) { return b && (b->ramp_left > 0 || b->low != b->high) ? 1u : 0u; }
ms_status ms_haptic_bands_process(ms_haptic_bands* b, float* x, uint32_t frames) {
    if (!b || (!x && frames)) return MS_ERR_INVALID_ARGUMENT;
    for (uint32_t n = 0; n < frames; ++n) {
        if (b->ramp_left > 0) {
            // Raised-cosine ramp: no corner at either end, so the change itself adds no broadband edge.
            const double w = --b->ramp_left == 0 ? 1.0 : .5 - .5 * std::cos(kPi * double(b->ramp_length - b->ramp_left) / b->ramp_length);
            b->low = b->from_low + (b->to_low - b->from_low) * w;
            b->high = b->from_high + (b->to_high - b->from_high) * w;
            if (b->from_log_split != b->to_log_split) {
                b->log_split = b->from_log_split + (b->to_log_split - b->from_log_split) * w;
                b->design();
            }
        }
        for (int ch = 0; ch < 2; ++ch) {
            double l1, h1, low, high, unused;
            b->first[ch].run(x[2 * n + ch], b->a1, b->a2, b->a3, b->k, l1, h1);
            b->lower[ch].run(l1, b->a1, b->a2, b->a3, b->k, low, unused);
            b->upper[ch].run(h1, b->a1, b->a2, b->a3, b->k, unused, high);
            x[2 * n + ch] = float(b->low * low + b->high * high);
        }
    }
    return MS_OK;
}
void ms_haptic_bands_reset(ms_haptic_bands* b) {
    if (!b) return;
    for (int ch = 0; ch < 2; ++ch) b->first[ch] = b->lower[ch] = b->upper[ch] = Svf{};
}

// ---- Accessibility -------------------------------------------------------------------------------------------------------
ms_status ms_haptic_mono_fold(float* x, uint32_t frames, float amount) {
    if ((!x && frames) || !finite(amount)) return MS_ERR_INVALID_ARGUMENT;
    amount = clamp01(amount);
    if (amount == 0) return MS_OK;
    for (uint32_t n = 0; n < frames; ++n) {
        const float l = x[2 * n], r = x[2 * n + 1], m = .5f * (l + r);
        x[2 * n] = l + amount * (m - l);
        x[2 * n + 1] = r + amount * (m - r);
    }
    return MS_OK;
}

void ms_haptic_direction_params_default(ms_haptic_direction_params* p) {
    if (!p) return;
    p->far_hand = .06f;
    p->front_hz = 190;
    p->rear_hz = 80;
    p->pulse_s = .045f;
    p->gap_s = .07f;
    p->rear_threshold = .25f;
    p->min_level = .35f;
    p->max_level = .9f;
    p->mono = 0;
}

ms_status ms_haptic_direction_cue_for(ms_vec3 d, float urgency, const ms_haptic_direction_params* params, ms_haptic_direction_cue* out) {
    if (!out || !finite(d.x) || !finite(d.y) || !finite(d.z) || !finite(urgency)) return MS_ERR_INVALID_ARGUMENT;
    ms_haptic_direction_params p;
    if (params) p = *params;
    else ms_haptic_direction_params_default(&p);
    if (!(p.far_hand >= 0 && p.far_hand <= 1 && p.front_hz > 0 && p.rear_hz > 0 && p.pulse_s > 0 && p.pulse_s <= 1 && p.gap_s >= 0 &&
          p.gap_s <= 1 && p.rear_threshold >= 0 && p.rear_threshold <= 1 && p.min_level >= 0 && p.max_level <= 1 &&
          p.min_level <= p.max_level))
        return MS_ERR_INVALID_ARGUMENT;
    const float h = std::sqrt(d.x * d.x + d.z * d.z);
    const float pan = h > 1e-6f ? std::clamp(d.x / h, -1.f, 1.f) : 0.f, forward = h > 1e-6f ? -d.z / h : 1.f;
    const bool behind = forward < -p.rear_threshold;
    ms_haptic_direction_cue c{};
    c.pan = pan;
    c.rear = std::max(0.f, -forward);
    if (p.mono) {
        c.left = c.right = 1;
        c.pulses = behind ? 3 : std::fabs(pan) > .7f ? 2 : 1;
    } else {
        const double a = (double(pan) + 1) * kPi / 4;
        const float l = float(std::cos(a)), r = float(std::sin(a)), top = std::max(l, r);
        c.left = std::max(l / top, p.far_hand);
        c.right = std::max(r / top, p.far_hand);
        c.pulses = behind ? 2 : 1;
    }
    c.frequency_hz = p.front_hz + (p.rear_hz - p.front_hz) * c.rear;
    c.pulse_s = p.pulse_s;
    c.gap_s = p.gap_s;
    c.level = p.min_level + (p.max_level - p.min_level) * clamp01(urgency);
    *out = c;
    return MS_OK;
}

uint32_t ms_haptic_direction_cue_frames(const ms_haptic_direction_cue* c, float rate) {
    if (!c || !finite(rate) || rate <= 0 || c->pulses == 0) return 0;
    return uint32_t(std::lround((c->pulses * double(c->pulse_s) + (c->pulses - 1) * double(c->gap_s)) * rate));
}

ms_status ms_haptic_direction_cue_render(const ms_haptic_direction_cue* c, float rate, float* x, uint32_t frames) {
    if (!c || !finite(rate) || rate < 1000 || (!x && frames)) return MS_ERR_INVALID_ARGUMENT;
    const double pulse = double(c->pulse_s) * rate, period = (double(c->pulse_s) + c->gap_s) * rate;
    for (uint32_t k = 0; k < c->pulses; ++k) {
        const double start = k * period;
        const uint32_t first = uint32_t(std::ceil(start)), length = uint32_t(pulse);
        for (uint32_t i = 0; i < length && first + i < frames; ++i) {
            const double t = (first + i - start) / rate, w = .5 - .5 * std::cos(2 * kPi * (first + i - start) / pulse);
            const float s = float(c->level * w * std::sin(2 * kPi * c->frequency_hz * t));
            x[2 * (first + i)] += s * c->left;
            x[2 * (first + i) + 1] += s * c->right;
        }
    }
    return MS_OK;
}

}  // extern "C"
