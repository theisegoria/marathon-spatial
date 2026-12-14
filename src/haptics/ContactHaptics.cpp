// SPDX-License-Identifier: Apache-2.0
// Contact haptics: vibration synthesised from simulated contacts (marathon_spatial_contact_haptics.h).
#include "marathon_spatial/marathon_spatial_contact_haptics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string_view>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr std::size_t kKey = MS_CONTACT_HAPTICS_NAME_LENGTH;
constexpr std::uint32_t kEqInterval = 64;  // continuous contacts re-read the curve every this many frames

// Threshold curve (see the header): frequency in Hz, peak displacement threshold in dB relative to 250 Hz.
// 40-250 Hz: 12 dB per doubling of frequency (39.863 log10(250 / f)), the published large-contactor slope.
// Below 40 Hz and above 250 Hz: estimated shape (non-Pacinian plateau; the rise above the Pacinian minimum).
struct ThresholdPoint { float hz, db; };
constexpr std::array<ThresholdPoint, 17> kThreshold{{
    {10.f, 35.0f}, {16.f, 34.0f}, {25.f, 33.0f},                                          // estimate
    {40.f, 31.73f}, {63.f, 23.86f}, {80.f, 19.73f}, {100.f, 15.86f}, {125.f, 12.0f},      // published slope
    {160.f, 7.73f}, {200.f, 3.86f}, {250.f, 0.0f},                                        // published slope
    {320.f, 2.0f}, {400.f, 5.0f}, {500.f, 8.0f}, {640.f, 12.0f}, {800.f, 16.0f}, {1000.f, 20.0f}}};  // estimate

bool finite(float v) noexcept { return std::isfinite(v); }

struct Row {
    char key[kKey]{};
    ms_contact_pair_params p{};
    bool used{};
};

// A damped sinusoid as a rotating phasor: out = imag(z), z *= r e^{iw} each sample (plain arithmetic, no complex runtime).
struct Partial {
    double zr{}, zi{}, cr{1.0}, ci{};
    double magnitude() const noexcept { return std::sqrt(zr * zr + zi * zi); }
    double step() noexcept {
        const double out = zi, r = zr * cr - zi * ci;
        zi = zr * ci + zi * cr;
        zr = r;
        return out;
    }
};

struct ImpactVoice {
    bool active{};
    std::uint32_t delay{};
    std::uint32_t count{};
    std::array<Partial, 1 + MS_CONTACT_HAPTICS_MAX_MODES> partials{};
    float left{1}, right{1};
    double energy() const noexcept {
        double e = 0;
        for (std::uint32_t i = 0; i < count; ++i) e += partials[i].magnitude();
        return e;
    }
};

struct Contact {
    bool active{}, ending{};
    std::uint64_t id{};
    ms_contact_continuous target{}, now{};
    std::uint64_t idleFrames{};
    float fade{1}, fadeStep{};
    std::uint32_t rng{1};
    double sawPhase{}, cycleRate{1}, cycleAmp{1};
    double rollPhase{}, turnPhase{};
    double lp1{}, lp2{};
    float scrapeLevel{}, rollLevel{};  // drive amplitudes, refreshed every kEqInterval frames
    double scrapeRate{}, rollRate{}, turnRate{};
    std::uint32_t eqCountdown{};
    bool started{};
};

std::uint32_t xorshift(std::uint32_t& s) noexcept {
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}
double unit(std::uint32_t& s) noexcept { return double(xorshift(s) >> 8) * (1.0 / 16777216.0); }

double polyblep(double t, double dt) noexcept {
    if (t < dt) { t /= dt; return t + t - t * t - 1.0; }
    if (t > 1.0 - dt) { t = (t - 1.0) / dt; return t * t + t + t + 1.0; }
    return 0.0;
}

bool validKey(const char* key) noexcept {
    if (!key) return false;
    const std::size_t n = std::strlen(key);
    if (n == 0 || n >= kKey) return false;
    for (std::size_t i = 0; i < n; ++i) {
        const char c = key[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_')) return false;
    }
    return true;
}

bool validParams(const ms_contact_pair_params& p) noexcept {
    const float all[] = {p.hardness, p.reference_impulse_ns, p.impact_gain, p.transient_hz, p.transient_ms, p.contact_brightness,
                         p.impulse_exponent, p.body_gain, p.body_decay_scale, p.scrape_gain, p.scrape_grain_m, p.scrape_irregularity,
                         p.scrape_reference_speed, p.reference_force_n, p.roll_gain, p.roll_ripple_m, p.roll_reference_speed,
                         p.roll_out_of_round};
    for (float v : all)
        if (!finite(v) || v < 0) return false;
    return p.hardness <= 1 && p.scrape_irregularity <= 1 && p.roll_out_of_round <= 1 && p.impulse_exponent <= 2 &&
           p.reference_impulse_ns > 0 && p.transient_hz >= 1 && p.transient_ms > 0 && p.scrape_grain_m > 0 &&
           p.scrape_reference_speed > 0 && p.reference_force_n > 0 && p.roll_ripple_m > 0 && p.roll_reference_speed > 0 &&
           p.body_decay_scale <= 100 && p.impact_gain <= 16 && p.body_gain <= 16 && p.scrape_gain <= 16 && p.roll_gain <= 16;
}

struct Field { const char* name; std::size_t offset; };
#define MS_FIELD(n) {#n, offsetof(ms_contact_pair_params, n)}
constexpr Field kFields[] = {
    MS_FIELD(hardness), MS_FIELD(reference_impulse_ns), MS_FIELD(impact_gain), MS_FIELD(transient_hz), MS_FIELD(transient_ms),
    MS_FIELD(contact_brightness), MS_FIELD(impulse_exponent), MS_FIELD(body_gain), MS_FIELD(body_decay_scale), MS_FIELD(scrape_gain),
    MS_FIELD(scrape_grain_m), MS_FIELD(scrape_irregularity), MS_FIELD(scrape_reference_speed), MS_FIELD(reference_force_n),
    MS_FIELD(roll_gain), MS_FIELD(roll_ripple_m), MS_FIELD(roll_reference_speed), MS_FIELD(roll_out_of_round)};
#undef MS_FIELD

}  // namespace

struct ms_contact_haptics {
    double rate{};
    ms_contact_haptics_config c{};
    std::vector<Row> rows;
    std::uint32_t rowCount{};
    std::vector<ImpactVoice> impacts;
    std::vector<Contact> contacts;
    std::array<std::uint64_t, MS_CONTACT_FALLBACK_COUNT> fallbacks{};
    ms_contact_haptics_meter meter{};
    double smoothing{};  // one-pole coefficient

    double top() const noexcept { return std::min<double>(c.band_top_hz, rate * 0.45); }
    int32_t find(std::string_view key) const noexcept {
        for (std::uint32_t i = 0; i < rowCount; ++i)
            if (key == rows[i].key) return int32_t(i);
        return -1;
    }
    double eq(double hz) const noexcept { return ms_contact_haptics_equal_felt_gain(this, float(hz)); }
    void pan(float pan, float& l, float& r) const noexcept {
        // Constant-maximum pan: centre feeds both hands fully (a host that pans later passes 0), an edge keeps the floor.
        const double p = std::clamp(finite(pan) ? double(pan) : 0.0, -1.0, 1.0), th = (p + 1) * kPi / 4;
        l = float(std::max<double>(c.far_hand_floor, std::min(1.0, std::sqrt(2.0) * std::cos(th))));
        r = float(std::max<double>(c.far_hand_floor, std::min(1.0, std::sqrt(2.0) * std::sin(th))));
    }
    const ms_contact_pair_params& row(int32_t i) const noexcept {
        return rows[(i >= 0 && std::uint32_t(i) < rowCount) ? std::uint32_t(i) : 0u].p;
    }
    void refreshContact(Contact& k) const noexcept {
        const auto& p = row(k.now.row);
        const double t = top(), g = double(c.full_scale) * std::max(0.f, k.now.gain);
        const double force = std::tanh(std::max(0.f, k.now.normal_force_n) / p.reference_force_n);
        k.scrapeRate = std::clamp(double(k.now.slip_speed) / p.scrape_grain_m, 0.0, t);
        const double sv = std::min(1.0, std::sqrt(double(std::max(0.f, k.now.slip_speed)) / p.scrape_reference_speed));
        k.scrapeLevel = k.now.slip_speed > 1e-3f && k.scrapeRate > 0.5 ? float(p.scrape_gain * sv * force * g * eq(k.scrapeRate)) : 0.f;
        k.rollRate = std::clamp(double(k.now.rolling_speed) / p.roll_ripple_m, 0.0, t);
        const double rv = std::min(1.0, std::sqrt(double(std::max(0.f, k.now.rolling_speed)) / p.roll_reference_speed));
        k.rollLevel = k.now.rolling_speed > 1e-3f && k.rollRate > 0.5 ? float(p.roll_gain * rv * force * g * eq(k.rollRate)) : 0.f;
        k.turnRate = k.now.radius_m > 1e-4f ? std::min(t, double(k.now.rolling_speed) / (kTwoPi * k.now.radius_m)) : 0.0;
    }
};

extern "C" {

void ms_contact_pair_params_default(ms_contact_pair_params* p) {
    if (!p) return;
    // Uncalibrated presentation defaults for an unknown material pair; the table supplies the real rows.
    *p = ms_contact_pair_params{};
    p->hardness = .5f;
    p->reference_impulse_ns = .5f;
    p->impact_gain = 1.f;
    p->transient_hz = 120.f;
    p->transient_ms = 12.f;
    p->contact_brightness = .5f;
    p->impulse_exponent = .2f;
    p->body_gain = .6f;
    p->body_decay_scale = .5f;
    p->scrape_gain = .5f;
    p->scrape_grain_m = .004f;
    p->scrape_irregularity = .5f;
    p->scrape_reference_speed = 1.f;
    p->reference_force_n = 20.f;
    p->roll_gain = .4f;
    p->roll_ripple_m = .01f;
    p->roll_reference_speed = 1.f;
    p->roll_out_of_round = .2f;
}

void ms_contact_haptics_config_default(ms_contact_haptics_config* c) {
    if (!c) return;
    *c = ms_contact_haptics_config{};
    c->max_impacts = 16;
    c->max_contacts = 8;
    c->max_table_rows = 512;
    c->full_scale = .5f;
    c->weighting = 1.f;
    c->max_boost_db = 12.f;
    c->domain = MS_CONTACT_DRIVE_ACCELERATION;
    c->band_top_hz = 500.f;
    c->far_hand_floor = .12f;
    c->contact_hold_seconds = .4f;
    c->smoothing_ms = 20.f;
    c->seed = 1;
}

ms_status ms_contact_haptics_create(float sample_rate, const ms_contact_haptics_config* config, ms_contact_haptics** out) {
    if (!out) return MS_ERR_INVALID_ARGUMENT;
    *out = nullptr;
    if (!(finite(sample_rate) && sample_rate >= 2000.f && sample_rate <= 192000.f)) return MS_ERR_INVALID_ARGUMENT;
    ms_contact_haptics_config c;
    ms_contact_haptics_config_default(&c);
    if (config) c = *config;
    if (c.max_impacts < 1 || c.max_impacts > 64 || c.max_contacts < 1 || c.max_contacts > 64 || c.max_table_rows < 1 ||
        c.max_table_rows > 1024 || !(finite(c.full_scale) && c.full_scale > 0 && c.full_scale <= 1) ||
        !(finite(c.weighting) && c.weighting >= 0 && c.weighting <= 1) || !(finite(c.max_boost_db) && c.max_boost_db >= 0 && c.max_boost_db <= 40) ||
        (c.domain != MS_CONTACT_DRIVE_ACCELERATION && c.domain != MS_CONTACT_DRIVE_DISPLACEMENT) ||
        !(finite(c.band_top_hz) && c.band_top_hz >= 50 && c.band_top_hz <= 2000) || !(finite(c.far_hand_floor) && c.far_hand_floor >= 0 && c.far_hand_floor <= 1) ||
        !(finite(c.contact_hold_seconds) && c.contact_hold_seconds > 0 && c.contact_hold_seconds <= 10) ||
        !(finite(c.smoothing_ms) && c.smoothing_ms >= 0 && c.smoothing_ms <= 1000))
        return MS_ERR_INVALID_ARGUMENT;
    auto* h = new (std::nothrow) ms_contact_haptics;
    if (!h) return MS_ERR_OUT_OF_MEMORY;
    try {
        h->rate = sample_rate;
        h->c = c;
        h->rows.assign(c.max_table_rows, Row{});
        h->impacts.assign(c.max_impacts, ImpactVoice{});
        h->contacts.assign(c.max_contacts, Contact{});
    } catch (...) {
        delete h;
        return MS_ERR_OUT_OF_MEMORY;
    }
    std::snprintf(h->rows[0].key, kKey, "generic");
    ms_contact_pair_params_default(&h->rows[0].p);
    h->rows[0].used = true;
    h->rowCount = 1;
    h->smoothing = c.smoothing_ms <= 0 ? 1.0 : 1.0 - std::exp(-1.0 / (c.smoothing_ms * 1e-3 * sample_rate));
    *out = h;
    return MS_OK;
}

void ms_contact_haptics_destroy(ms_contact_haptics* h) { delete h; }

ms_status ms_contact_haptics_set_row(ms_contact_haptics* h, const char* key, const ms_contact_pair_params* p) {
    if (!h || !validKey(key) || !p || !validParams(*p)) return MS_ERR_INVALID_ARGUMENT;
    int32_t i = h->find(key);
    if (i < 0) {
        if (h->rowCount >= h->rows.size()) return MS_ERR_LIMIT_REACHED;
        i = int32_t(h->rowCount++);
        std::snprintf(h->rows[std::size_t(i)].key, kKey, "%s", key);
        h->rows[std::size_t(i)].used = true;
    }
    h->rows[std::size_t(i)].p = *p;
    return MS_OK;
}

ms_status ms_contact_haptics_load_table(ms_contact_haptics* h, const char* text, std::size_t length, uint32_t* refused) {
    if (refused) *refused = 0;
    if (!h || (!text && length)) return MS_ERR_INVALID_ARGUMENT;
    std::uint32_t bad = 0, loaded = 0;
    bool any = false;
    std::size_t at = 0;
    while (at < length) {
        std::size_t end = at;
        while (end < length && text[end] != '\n') ++end;
        std::string_view line(text + at, end - at);
        at = end + 1;
        if (const auto hash = line.find('#'); hash != std::string_view::npos) line = line.substr(0, hash);
        std::array<std::string_view, 40> tokens{};
        std::size_t n = 0, pos = 0;
        while (pos < line.size()) {
            while (pos < line.size() && (line[pos] == ' ' || line[pos] == '\t' || line[pos] == '\r')) ++pos;
            std::size_t start = pos;
            while (pos < line.size() && line[pos] != ' ' && line[pos] != '\t' && line[pos] != '\r') ++pos;
            if (pos > start) {
                if (n == tokens.size()) { ++bad; break; }
                tokens[n++] = line.substr(start, pos - start);
            }
        }
        if (n == 0) continue;
        any = true;
        char key[kKey]{};
        if (tokens[0].size() >= kKey) { ++bad; continue; }
        std::memcpy(key, tokens[0].data(), tokens[0].size());
        if (!validKey(key)) { ++bad; continue; }
        const int32_t existing = h->find(key);
        ms_contact_pair_params p = h->rows[existing >= 0 ? std::size_t(existing) : 0u].p;
        for (std::size_t t = 1; t < n; ++t) {
            const auto eqs = tokens[t].find('=');
            if (eqs == std::string_view::npos) { ++bad; continue; }
            const std::string_view name = tokens[t].substr(0, eqs), value = tokens[t].substr(eqs + 1);
            const Field* f = nullptr;
            for (const auto& candidate : kFields)
                if (name == candidate.name) { f = &candidate; break; }
            char buffer[48]{};
            if (!f || value.empty() || value.size() >= sizeof buffer) { ++bad; continue; }
            std::memcpy(buffer, value.data(), value.size());
            char* stop = nullptr;
            const float v = std::strtof(buffer, &stop);
            if (stop != buffer + value.size() || !finite(v)) { ++bad; continue; }
            ms_contact_pair_params trial = p;
            std::memcpy(reinterpret_cast<unsigned char*>(&trial) + f->offset, &v, sizeof v);
            if (!validParams(trial)) { ++bad; continue; }
            p = trial;
        }
        if (ms_contact_haptics_set_row(h, key, &p) == MS_OK) ++loaded;
        else ++bad;
    }
    if (refused) *refused = bad;
    return any && loaded == 0 ? MS_ERR_BAD_FILE : MS_OK;
}

uint32_t ms_contact_haptics_row_count(const ms_contact_haptics* h) { return h ? h->rowCount : 0; }

int32_t ms_contact_haptics_resolve(ms_contact_haptics* h, const char* class_a, const char* class_b, ms_contact_fallback* taken) {
    if (!h) return 0;
    const char* a = class_a && *class_a ? class_a : "generic";
    const char* b = class_b && *class_b ? class_b : "generic";
    char key[2 * kKey + 2];
    auto pick = [&](int32_t row, ms_contact_fallback level) {
        ++h->fallbacks[std::size_t(level)];
        if (taken) *taken = level;
        return row;
    };
    std::snprintf(key, sizeof key, "%s__%s", a, b);
    if (const int32_t r = h->find(key); r >= 0) return pick(r, MS_CONTACT_EXACT);
    std::snprintf(key, sizeof key, "%s__%s", b, a);
    if (const int32_t r = h->find(key); r >= 0) return pick(r, MS_CONTACT_SWAPPED);
    const int32_t ra = h->find(a), rb = h->find(b);
    const float ha = h->row(ra >= 0 ? ra : 0).hardness, hb = h->row(rb >= 0 ? rb : 0).hardness;
    const bool aSofter = ha <= hb;  // a tie keeps the order given
    const char* softer = aSofter ? a : b;
    const int32_t rs = aSofter ? ra : rb, rh = aSofter ? rb : ra;
    std::snprintf(key, sizeof key, "%s__generic", softer);
    if (const int32_t r = h->find(key); r >= 0) return pick(r, MS_CONTACT_SOFTER_GENERIC);
    if (rs >= 0) return pick(rs, MS_CONTACT_SOFTER_ALONE);
    if (rh >= 0) return pick(rh, MS_CONTACT_HARDER_ALONE);
    return pick(0, MS_CONTACT_GENERIC);
}

void ms_contact_haptics_fallback_counts(const ms_contact_haptics* h, uint64_t* counts) {
    if (!h || !counts) return;
    for (std::size_t i = 0; i < MS_CONTACT_FALLBACK_COUNT; ++i) counts[i] = h->fallbacks[i];
}
void ms_contact_haptics_reset_counts(ms_contact_haptics* h) {
    if (h) h->fallbacks.fill(0);
}

ms_status ms_contact_haptics_get_row(const ms_contact_haptics* h, int32_t row, ms_contact_pair_params* p, char* key, std::size_t capacity) {
    if (!h || row < 0 || std::uint32_t(row) >= h->rowCount) return MS_ERR_NOT_FOUND;
    if (p) *p = h->rows[std::size_t(row)].p;
    if (key && capacity) std::snprintf(key, capacity, "%s", h->rows[std::size_t(row)].key);
    return MS_OK;
}

ms_contact_weight ms_contact_haptics_weight(const ms_contact_haptics* h, int32_t row, float impulse) {
    if (!h || !finite(impulse)) return MS_CONTACT_LIGHT;
    const float ref = h->row(row).reference_impulse_ns;
    return impulse < .5f * ref ? MS_CONTACT_LIGHT : impulse < 2.f * ref ? MS_CONTACT_MEDIUM : MS_CONTACT_HEAVY;
}

std::size_t ms_contact_haptics_bank_name(ms_contact_haptics_kind kind, const char* a, const char* b, ms_contact_weight weight, char* out,
                                         std::size_t capacity) {
    static constexpr const char* kinds[] = {"impact", "scrape", "roll", "settle", "rattle"};
    static constexpr const char* weights[] = {"light", "medium", "heavy"};
    if (unsigned(kind) > 4u || unsigned(weight) > 2u || !validKey(a) || !validKey(b)) return 0;
    const int n = std::snprintf(out, out ? capacity : 0, "contact.%s.%s__%s.%s", kinds[kind], a, b, weights[weight]);
    return n < 0 ? 0 : std::size_t(n) + 1;
}

float ms_contact_haptics_threshold_db(float hz) {
    if (!finite(hz) || hz <= kThreshold.front().hz) return kThreshold.front().db;
    if (hz >= kThreshold.back().hz) return kThreshold.back().db;
    for (std::size_t i = 1; i < kThreshold.size(); ++i)
        if (hz <= kThreshold[i].hz) {
            const auto& p0 = kThreshold[i - 1];
            const auto& p1 = kThreshold[i];
            const double t = std::log(double(hz) / p0.hz) / std::log(double(p1.hz) / p0.hz);
            return float(p0.db + t * (p1.db - p0.db));
        }
    return kThreshold.back().db;
}

float ms_contact_haptics_equal_felt_gain(const ms_contact_haptics* h, float hz) {
    if (!h || !finite(hz) || hz <= 0) return 1.f;
    double db = ms_contact_haptics_threshold_db(hz);
    // Acceleration amplitude for a displacement d at f is (2 pi f)^2 d: +40 log10(f / 250) dB relative to 250 Hz.
    if (h->c.domain == MS_CONTACT_DRIVE_ACCELERATION) db += 40.0 * std::log10(std::clamp(double(hz), 10.0, 1000.0) / 250.0);
    db = std::clamp(db * h->c.weighting, -40.0, double(h->c.max_boost_db));
    return float(std::pow(10.0, db / 20.0));
}

ms_status ms_contact_haptics_impact(ms_contact_haptics* h, const ms_contact_impact* in) {
    if (!h || !in) return MS_ERR_INVALID_ARGUMENT;
    if (!finite(in->impulse_ns) || in->impulse_ns < 0 || !finite(in->contact_seconds) || in->contact_seconds < 0 || !finite(in->gain) ||
        in->gain < 0 || in->mode_count > MS_CONTACT_HAPTICS_MAX_MODES)
        return MS_ERR_INVALID_ARGUMENT;
    const auto& p = h->row(in->row);
    const double ratio = in->impulse_ns / p.reference_impulse_ns, strength = std::tanh(ratio);
    const double scale = double(h->c.full_scale) * in->gain * strength;
    if (!(scale > 1e-7)) return MS_OK;
    const double top = h->top(), rate = h->rate;
    ImpactVoice v;
    v.active = true;
    v.delay = in->frame_offset;
    h->pan(in->pan, v.left, v.right);
    auto add = [&](double hz, double tau, double amplitude) {
        if (!(amplitude > 1e-9) || !(tau > 0) || v.count >= v.partials.size()) return;
        const double w = kTwoPi * hz / rate, r = std::exp(-1.0 / (tau * rate));
        v.partials[v.count].zr = amplitude;
        v.partials[v.count].zi = 0.0;
        v.partials[v.count].cr = r * std::cos(w);
        v.partials[v.count].ci = r * std::sin(w);
        ++v.count;
    };
    // The transient: from the Hertz contact time when known, else the row's own pitch and length scaled by the impulse.
    double hz, tau;
    if (in->contact_seconds > 0) {
        hz = p.contact_brightness / in->contact_seconds;
        tau = 1.5 * in->contact_seconds + p.transient_ms * 1e-3 / 4;
    } else {
        const double k = std::pow(std::max(ratio, 1e-3), double(p.impulse_exponent));
        hz = p.transient_hz * k;
        tau = p.transient_ms * 1e-3 / k;
    }
    hz = std::clamp(hz, 10.0, top);
    tau = std::clamp(tau, 0.5e-3, 0.5);
    add(hz, tau, p.impact_gain * scale * h->eq(hz));
    // The struck body's own modes inside the touch band.
    for (std::uint32_t m = 0; m < in->mode_count; ++m) {
        const float f = in->mode_hz[m], a = in->mode_amplitude[m], d = in->mode_decay_seconds[m];
        if (!finite(f) || !finite(a) || !finite(d) || f <= 0 || a <= 0 || d <= 0) continue;
        if (f > top) { ++h->meter.modes_dropped; continue; }
        add(f, std::clamp(double(d) * p.body_decay_scale, 2e-3, 2.0), p.body_gain * scale * std::min(a, 1.f) * h->eq(f));
    }
    if (!v.count) return MS_OK;
    ++h->meter.impacts;
    ImpactVoice* slot = nullptr;
    for (auto& candidate : h->impacts)
        if (!candidate.active) { slot = &candidate; break; }
    if (!slot) {
        for (auto& candidate : h->impacts)
            if (!slot || candidate.energy() < slot->energy()) slot = &candidate;
        if (slot->energy() > v.energy()) return MS_OK;  // quieter than everything ringing: not felt
        ++h->meter.impacts_replaced;
    }
    *slot = v;
    return MS_OK;
}

ms_status ms_contact_haptics_contact(ms_contact_haptics* h, uint64_t id, const ms_contact_continuous* in) {
    if (!h || !in || !id) return MS_ERR_INVALID_ARGUMENT;
    if (!finite(in->normal_force_n) || in->normal_force_n < 0 || !finite(in->slip_speed) || in->slip_speed < 0 || !finite(in->rolling_speed) ||
        in->rolling_speed < 0 || !finite(in->radius_m) || in->radius_m < 0 || !finite(in->gain) || in->gain < 0 || !finite(in->pan))
        return MS_ERR_INVALID_ARGUMENT;
    Contact* slot = nullptr;
    for (auto& k : h->contacts)
        if (k.active && k.id == id) { slot = &k; break; }
    if (!slot) {
        for (auto& k : h->contacts)
            if (!k.active) { slot = &k; break; }
        if (!slot) {
            auto loud = [](const ms_contact_continuous& c) { return c.normal_force_n * c.gain * (c.slip_speed + c.rolling_speed); };
            for (auto& k : h->contacts)
                if (!slot || loud(k.target) * k.fade < loud(slot->target) * slot->fade) slot = &k;
            if (loud(slot->target) * slot->fade >= loud(*in)) { ++h->meter.contacts_refused; return MS_ERR_LIMIT_REACHED; }
        }
        Contact fresh;
        fresh.active = true;
        fresh.id = id;
        fresh.rng = (h->c.seed * 2654435761u) ^ std::uint32_t(id * 0x9E3779B97F4A7C15ull >> 32);
        if (!fresh.rng) fresh.rng = 1;
        *slot = fresh;
    }
    slot->target = *in;
    slot->idleFrames = 0;
    slot->ending = false;
    slot->fade = 1;
    if (!slot->started) {
        slot->now = *in;
        slot->started = true;
        h->refreshContact(*slot);
    } else if (slot->now.row != in->row) {
        slot->now.row = in->row;
    }
    return MS_OK;
}

void ms_contact_haptics_end_contact(ms_contact_haptics* h, uint64_t id) {
    if (!h || !id) return;
    for (auto& k : h->contacts)
        if (k.active && k.id == id && !k.ending) {
            k.ending = true;
            k.fadeStep = float(1.0 / std::max(1.0, h->c.smoothing_ms * 1e-3 * h->rate));
        }
}

ms_status ms_contact_haptics_render(ms_contact_haptics* h, uint32_t frames, float* left, float* right) {
    if (!h || (frames && (!left || !right)) || (frames && left == right)) return MS_ERR_INVALID_ARGUMENT;
    std::fill(left, left + frames, 0.f);
    std::fill(right, right + frames, 0.f);
    const double rate = h->rate;
    // Impacts.
    for (auto& v : h->impacts) {
        if (!v.active) continue;
        for (uint32_t n = 0; n < frames; ++n) {
            if (v.delay) { --v.delay; continue; }
            double x = 0;
            for (std::uint32_t i = 0; i < v.count; ++i) x += v.partials[i].step();
            left[n] += float(x * v.left);
            right[n] += float(x * v.right);
            if ((n & 63u) == 63u && v.energy() < 1e-6) { v.active = false; break; }
        }
        if (v.active && !v.delay && v.energy() < 1e-6) v.active = false;
    }
    // Continuous contacts.
    const double hold = h->c.contact_hold_seconds * rate, a = h->smoothing, top = h->top();
    const double lp = 1.0 - std::exp(-kTwoPi * top / rate);
    for (auto& k : h->contacts) {
        if (!k.active) continue;
        const auto& p = h->row(k.now.row);
        float gl, gr;
        h->pan(k.target.pan, gl, gr);
        for (uint32_t n = 0; n < frames; ++n) {
            if (!k.ending && ++k.idleFrames > std::uint64_t(hold)) {
                k.ending = true;
                k.fadeStep = float(1.0 / std::max(1.0, h->c.smoothing_ms * 1e-3 * rate));
            }
            if (k.ending) {
                k.fade -= k.fadeStep;
                if (k.fade <= 0) { k.active = false; break; }
            }
            k.now.normal_force_n += float(a * (k.target.normal_force_n - k.now.normal_force_n));
            k.now.slip_speed += float(a * (k.target.slip_speed - k.now.slip_speed));
            k.now.rolling_speed += float(a * (k.target.rolling_speed - k.now.rolling_speed));
            k.now.radius_m = k.target.radius_m;
            k.now.gain += float(a * (k.target.gain - k.now.gain));
            if (k.eqCountdown == 0) { h->refreshContact(k); k.eqCountdown = kEqInterval; }
            --k.eqCountdown;
            double x = 0;
            if (k.scrapeLevel > 0) {
                // Stick-slip: force builds while the surfaces stick and drops when they slip, once per grain.
                const double dt = std::min(0.45, k.scrapeRate * k.cycleRate / rate);
                k.sawPhase += dt;
                if (k.sawPhase >= 1.0) {
                    k.sawPhase -= std::floor(k.sawPhase);
                    const double irr = p.scrape_irregularity;
                    k.cycleRate = 1.0 + irr * (unit(k.rng) - 0.5);
                    k.cycleAmp = 1.0 - irr * 0.7 * unit(k.rng);
                }
                const double saw = 2.0 * k.sawPhase - 1.0 - polyblep(k.sawPhase, dt);
                x += k.scrapeLevel * k.cycleAmp * saw;
            }
            if (k.rollLevel > 0) {
                k.rollPhase += k.rollRate / rate;
                if (k.rollPhase >= 1.0) k.rollPhase -= std::floor(k.rollPhase);
                double m = 1.0;
                if (k.turnRate > 0) {
                    k.turnPhase += k.turnRate / rate;
                    if (k.turnPhase >= 1.0) k.turnPhase -= std::floor(k.turnPhase);
                    m = 1.0 - p.roll_out_of_round * 0.5 * (1.0 - std::sin(kTwoPi * k.turnPhase));
                }
                x += k.rollLevel * m * std::sin(kTwoPi * k.rollPhase);
            }
            // Two one-pole sections at the band top keep the sawtooth's harmonics in the touch band.
            k.lp1 += lp * (x - k.lp1);
            k.lp2 += lp * (k.lp1 - k.lp2);
            const double y = k.lp2 * k.fade;
            left[n] += float(y * gl);
            right[n] += float(y * gr);
        }
    }
    float pl = 0, pr = 0;
    for (uint32_t n = 0; n < frames; ++n) { pl = std::max(pl, std::abs(left[n])); pr = std::max(pr, std::abs(right[n])); }
    h->meter.peak_left = pl;
    h->meter.peak_right = pr;
    h->meter.impact_voices = 0;
    h->meter.contacts = 0;
    for (const auto& v : h->impacts) h->meter.impact_voices += v.active;
    for (const auto& k : h->contacts) h->meter.contacts += k.active;
    return MS_OK;
}

int ms_contact_haptics_active(const ms_contact_haptics* h) {
    if (!h) return 0;
    for (const auto& v : h->impacts)
        if (v.active) return 1;
    for (const auto& k : h->contacts)
        if (k.active) return 1;
    return 0;
}

void ms_contact_haptics_reset(ms_contact_haptics* h) {
    if (!h) return;
    for (auto& v : h->impacts) v = ImpactVoice{};
    for (auto& k : h->contacts) k = Contact{};
}

void ms_contact_haptics_get_meter(const ms_contact_haptics* h, ms_contact_haptics_meter* m) {
    if (h && m) *m = h->meter;
}

}  // extern "C"
