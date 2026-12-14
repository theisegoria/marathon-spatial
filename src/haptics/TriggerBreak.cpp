// SPDX-License-Identifier: Apache-2.0
// Trigger-break prediction from the last input reports. See marathon_spatial_trigger.h.
#include "marathon_spatial/marathon_spatial_trigger.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <new>
#include <optional>

namespace {
constexpr std::uint32_t kMaximumWindow = 16;

float pick(float v, float lo, float hi, float fallback) noexcept { return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; }

ms_trigger_break_params sanitised(const ms_trigger_break_params* in) noexcept {
    ms_trigger_break_params d;
    ms_trigger_break_params_default(&d);
    if (!in) return d;
    ms_trigger_break_params p = *in;
    p.break_position = pick(p.break_position, 0.02f, 1.0f, d.break_position);
    p.arm_position = pick(p.arm_position, 0.0f, p.break_position, std::min(d.arm_position, p.break_position));
    p.min_velocity = pick(p.min_velocity, 0.01f, 1000.0f, d.min_velocity);
    p.stop_velocity = pick(p.stop_velocity, 0.0f, p.min_velocity, std::min(d.stop_velocity, p.min_velocity));
    p.horizon_seconds = pick(p.horizon_seconds, 0.0f, 0.25f, d.horizon_seconds);
    p.tolerance_seconds = pick(p.tolerance_seconds, 0.0f, 0.25f, d.tolerance_seconds);
    p.rearm_position = pick(p.rearm_position, 0.0f, p.break_position, std::min(d.rearm_position, p.break_position));
    p.window = std::clamp<std::uint32_t>(p.window, 3, kMaximumWindow);
    p.margin = pick(p.margin, 0.0f, 1.0f, d.margin);
    return p;
}

// x(tau) = a + b tau + c tau^2, tau = t - t_last (so b is the rate now).
struct Fit { double a{}, b{}, c{}; };

std::optional<Fit> fit(const std::array<double, kMaximumWindow>& t, const std::array<double, kMaximumWindow>& x, std::uint32_t count,
                       std::uint32_t newest) {
    if (count < 2) return std::nullopt;
    const double t0 = t[newest];
    // Normal equations of the quadratic; with two reports, or a degenerate spread, the straight line.
    double s0 = 0, s1 = 0, s2 = 0, s3 = 0, s4 = 0, y0 = 0, y1 = 0, y2 = 0;
    for (std::uint32_t k = 0; k < count; ++k) {
        const std::uint32_t i = (newest + kMaximumWindow - k) % kMaximumWindow;
        const double u = t[i] - t0, u2 = u * u;
        s0 += 1; s1 += u; s2 += u2; s3 += u2 * u; s4 += u2 * u2;
        y0 += x[i]; y1 += x[i] * u; y2 += x[i] * u2;
    }
    const auto line = [&]() -> std::optional<Fit> {
        const double det = s0 * s2 - s1 * s1;
        if (!(std::fabs(det) > 1e-18)) return std::nullopt;
        return Fit{(y0 * s2 - y1 * s1) / det, (s0 * y1 - s1 * y0) / det, 0};
    };
    if (count < 3) return line();
    // Cramer's rule on [[s0 s1 s2][s1 s2 s3][s2 s3 s4]] [a b c] = [y0 y1 y2].
    const auto det3 = [](double a, double b, double c, double d, double e, double f, double g, double h, double i) {
        return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    };
    const double D = det3(s0, s1, s2, s1, s2, s3, s2, s3, s4);
    if (!(std::fabs(D) > 1e-24)) return line();
    return Fit{det3(y0, s1, s2, y1, s2, s3, y2, s3, s4) / D, det3(s0, y0, s2, s1, y1, s3, s2, y2, s4) / D, det3(s0, s1, y0, s1, s2, y1, s2, s3, y2) / D};
}

// The first tau > 0 at which the fitted curve reaches target, if it does before turning back.
std::optional<double> reach(const Fit& f, double target) {
    const double gap = target - f.a;
    if (gap <= 0) return 0.0;
    if (std::fabs(f.c) < 1e-9) return f.b > 0 ? std::optional<double>(gap / f.b) : std::nullopt;
    const double disc = f.b * f.b + 4 * f.c * gap;
    if (disc < 0) return std::nullopt;  // the curve turns back short of the target
    const double r = std::sqrt(disc);
    // Roots of c tau^2 + b tau - gap = 0; the smallest positive one.
    const double q = -0.5 * (f.b + (f.b >= 0 ? r : -r));
    std::optional<double> best;
    for (const double tau : {q / f.c, q != 0 ? -gap / q : -1.0})
        if (tau > 0 && std::isfinite(tau) && (!best || tau < *best)) best = tau;
    return best;
}
}  // namespace

struct ms_trigger_break {
    ms_trigger_break_params params{};
    std::array<double, kMaximumWindow> t{}, x{};
    std::uint32_t count{}, newest{kMaximumWindow - 1};
    bool broken{}, pending{};
    double predictedAt{};
    ms_trigger_break_stats stats{};
    double errorSum{};

    void cancel() noexcept { pending = false; ++stats.cancelled; }
};

extern "C" {

void ms_trigger_break_params_default(ms_trigger_break_params* p) {
    if (!p) return;
    p->break_position = 0.6f;
    p->arm_position = 0.08f;
    p->min_velocity = 3.0f;
    p->stop_velocity = 1.0f;
    p->horizon_seconds = 0.06f;
    p->tolerance_seconds = 0.024f;
    p->rearm_position = 0.4f;
    p->window = 5;
    p->margin = 0.1f;
}

ms_status ms_trigger_break_create(const ms_trigger_break_params* params, ms_trigger_break** predictor) {
    if (!predictor) return MS_ERR_INVALID_ARGUMENT;
    auto* p = new (std::nothrow) ms_trigger_break;
    if (!p) return MS_ERR_OUT_OF_MEMORY;
    p->params = sanitised(params);
    *predictor = p;
    return MS_OK;
}

void ms_trigger_break_destroy(ms_trigger_break* predictor) { delete predictor; }

ms_status ms_trigger_break_set_params(ms_trigger_break* predictor, const ms_trigger_break_params* params) {
    if (!predictor || !params) return MS_ERR_INVALID_ARGUMENT;
    predictor->params = sanitised(params);
    return MS_OK;
}

void ms_trigger_break_reset(ms_trigger_break* p) {
    if (!p) return;
    p->count = 0; p->newest = kMaximumWindow - 1;
    p->broken = p->pending = false;
}

ms_trigger_event ms_trigger_break_push(ms_trigger_break* p, double time, float travel, double lead, double* secondsToBreak) {
    if (secondsToBreak) *secondsToBreak = 0;
    if (!p || !std::isfinite(time) || !std::isfinite(travel)) return MS_TRIGGER_NONE;
    if (p->count && time <= p->t[p->newest]) return MS_TRIGGER_NONE;  // out of order or repeated: ignored
    const auto& s = p->params;
    p->newest = (p->newest + 1) % kMaximumWindow;
    p->t[p->newest] = time; p->x[p->newest] = std::clamp(double(travel), 0.0, 1.0);
    p->count = std::min(p->count + 1, s.window);

    if (p->broken) {
        if (travel < s.rearm_position) p->broken = false;
        return MS_TRIGGER_NONE;
    }
    if (travel >= s.break_position) {
        p->broken = true;
        if (p->pending) {
            p->pending = false;
            const double error = time - p->predictedAt;
            ++p->stats.confirmed;
            p->errorSum += error;
            p->stats.mean_error_seconds = p->errorSum / double(p->stats.confirmed);
            p->stats.worst_error_seconds = std::max(p->stats.worst_error_seconds, std::fabs(error));
            if (secondsToBreak) *secondsToBreak = error;
            return MS_TRIGGER_CONFIRM;
        }
        ++p->stats.unpredicted;
        return MS_TRIGGER_BREAK;
    }
    auto f = fit(p->t, p->x, p->count, p->newest);
    // Only braking is extrapolated: a pull still speeding up is taken at its present rate, because a quadratic carried forward
    // from the acceleration phase overshoots every pull that is about to stop (the first family test: most of the phantoms).
    if (f) f->c = std::min(f->c, 0.0);
    if (p->pending) {
        // Called off when the finger stops, slows or goes back, or when the break is overdue or has moved well past its moment.
        bool off = !f || f->b < s.stop_velocity || time > p->predictedAt + s.tolerance_seconds;
        if (!off && f) {
            const auto tau = reach(*f, s.break_position);
            off = !tau || time + *tau > p->predictedAt + s.tolerance_seconds;
        }
        if (off) { p->cancel(); return MS_TRIGGER_CANCEL; }
        return MS_TRIGGER_NONE;
    }
    if (!(lead > 0) || travel < s.arm_position || p->count < 3 || !f || f->b < s.min_velocity) return MS_TRIGGER_NONE;
    const auto tau = reach(*f, s.break_position);
    if (!tau || *tau > std::min<double>(lead, s.horizon_seconds)) return MS_TRIGGER_NONE;
    // Still moving fast at the break, and going on past it: not a finger braking to a stop near it.
    if (f->b + 2 * f->c * *tau < s.min_velocity) return MS_TRIGGER_NONE;
    if (s.margin > 0 && s.break_position + s.margin <= 1.0f && !reach(*f, s.break_position + s.margin)) return MS_TRIGGER_NONE;
    p->pending = true;
    p->predictedAt = time + *tau;
    ++p->stats.predicted;
    if (secondsToBreak) *secondsToBreak = *tau;
    return MS_TRIGGER_PREDICT;
}

int ms_trigger_break_pending(const ms_trigger_break* p) { return p && p->pending ? 1 : 0; }

ms_trigger_break_stats ms_trigger_break_get_stats(const ms_trigger_break* p) { return p ? p->stats : ms_trigger_break_stats{}; }

}  // extern "C"
