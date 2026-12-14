// SPDX-License-Identifier: Apache-2.0
// Head pose conditioning: a 1-euro filter on orientation and a re-centre on request. See marathon_spatial_head.h.
#include "marathon_spatial/marathon_spatial_head.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct Q {
    double x{}, y{}, z{}, w{1};
};
Q normalise(Q q) {
    const double n = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (!(n > 1e-12) || !std::isfinite(n)) return {};
    return {q.x / n, q.y / n, q.z / n, q.w / n};
}
Q conj(Q q) { return {-q.x, -q.y, -q.z, q.w}; }
Q mul(Q a, Q b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
double dot(Q a, Q b) { return a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w; }
// The angle of the rotation from a to b, radians, 0 to pi.
double angleBetween(Q a, Q b) { return 2.0 * std::acos(std::clamp(std::fabs(dot(a, b)), 0.0, 1.0)); }
Q slerp(Q a, Q b, double t) {
    double d = dot(a, b);
    if (d < 0) {
        b = {-b.x, -b.y, -b.z, -b.w};
        d = -d;
    }
    if (d > 0.9995) return normalise({a.x + t * (b.x - a.x), a.y + t * (b.y - a.y), a.z + t * (b.z - a.z), a.w + t * (b.w - a.w)});
    const double theta = std::acos(std::clamp(d, -1.0, 1.0)), s = std::sin(theta);
    const double wa = std::sin((1 - t) * theta) / s, wb = std::sin(t * theta) / s;
    return {wa * a.x + wb * b.x, wa * a.y + wb * b.y, wa * a.z + wb * b.z, wa * a.w + wb * b.w};
}
// Smoothing factor of a first-order low-pass at cut-off fc for a step dt (the 1-euro paper's alpha).
double alpha(double fc, double dt) {
    const double tau = 1.0 / (2.0 * kPi * fc);
    return 1.0 / (1.0 + tau / dt);
}
bool valid(const ms_head_filter_params& p) {
    return p.min_cutoff_hz >= 0.05f && p.min_cutoff_hz <= 30.f && p.beta >= 0.f && p.beta <= 100.f && p.derivative_cutoff_hz >= 0.1f &&
           p.derivative_cutoff_hz <= 30.f;
}

}  // namespace

struct ms_head_filter {
    ms_head_filter_params params{};
    bool started{};
    Q raw{}, filtered{}, reference{}, output{};
    double speed{}, time{};
};

extern "C" {

void ms_head_filter_params_default(ms_head_filter_params* p) {
    if (p) *p = {1.0f, 5.0f, 1.0f, 1u};
}

ms_status ms_head_filter_create(const ms_head_filter_params* params, ms_head_filter** filter) {
    if (!filter) return MS_ERR_INVALID_ARGUMENT;
    *filter = nullptr;
    ms_head_filter_params p;
    ms_head_filter_params_default(&p);
    if (params) p = *params;
    if (!valid(p)) return MS_ERR_INVALID_ARGUMENT;
    auto* f = new (std::nothrow) ms_head_filter;
    if (!f) return MS_ERR_OUT_OF_MEMORY;
    f->params = p;
    *filter = f;
    return MS_OK;
}

void ms_head_filter_destroy(ms_head_filter* f) { delete f; }

ms_quat ms_head_filter_push(ms_head_filter* f, ms_quat orientation, double seconds) {
    if (!f) return {0, 0, 0, 1};
    const Q q = normalise({orientation.x, orientation.y, orientation.z, orientation.w});
    if (!f->started || !std::isfinite(seconds)) {
        f->started = std::isfinite(seconds);
        f->raw = f->filtered = q;
        f->speed = 0;
        f->time = seconds;
    } else if (seconds > f->time) {
        const double dt = std::min(seconds - f->time, 1.0);
        // Turning speed from the raw poses, itself smoothed, sets the cut-off: low when still, high when turning.
        const double raw = angleBetween(f->raw, q) / dt;
        f->speed += alpha(f->params.derivative_cutoff_hz, dt) * (raw - f->speed);
        const double cutoff = f->params.min_cutoff_hz + f->params.beta * f->speed;
        f->filtered = f->params.smoothing ? normalise(slerp(f->filtered, q, alpha(cutoff, dt))) : q;
        f->raw = q;
        f->time = seconds;
    } else {
        const Q o = f->output;
        return {float(o.x), float(o.y), float(o.z), float(o.w)};
    }
    f->output = normalise(mul(conj(f->reference), f->filtered));
    if (f->output.w < 0) f->output = {-f->output.x, -f->output.y, -f->output.z, -f->output.w};
    return {float(f->output.x), float(f->output.y), float(f->output.z), float(f->output.w)};
}

void ms_head_filter_recenter(ms_head_filter* f) {
    if (!f) return;
    f->reference = f->filtered;
    f->output = {};
}

void ms_head_filter_reset(ms_head_filter* f) {
    if (!f) return;
    const ms_head_filter_params p = f->params;
    *f = {};
    f->params = p;
}

}  // extern "C"
