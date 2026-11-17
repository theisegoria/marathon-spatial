// SPDX-License-Identifier: Apache-2.0
#include "HeadLatency.hpp"

#include <algorithm>
#include <cmath>

namespace mspatial::core {

namespace {
constexpr double kMinVelocityStep = 0.002;  // Poses closer than 2 ms keep the last velocity: their difference is mostly noise.
constexpr double kMaxVelocityGap = 0.1;     // After a gap of 100 ms the head may have stopped: the velocity starts again from 0.
}  // namespace

void HeadPoseChannel::write(Quat q, std::uint64_t time, bool predictable, double ticksToSeconds, const HeadPredictionSettings& settings) noexcept {
    q = normalized(q);
    while (writing_.test_and_set(std::memory_order_acquire)) {
    }
    const std::uint64_t newest = histCount_ ? histT_[(histHead_ + kHistory - 1) % kHistory] : 0;
    if (time == 0 || !predictable || (histCount_ && (time < newest || static_cast<double>(time - newest) * ticksToSeconds > kMaxVelocityGap))) {
        omega = {};  // Untimed, out of order, or after a gap: start again.
        histCount_ = 0;
    }
    if (time != 0 && predictable && (histCount_ == 0 || time > newest)) {
        // The turn since the newest earlier pose at least window old (or the oldest kept), in listener axes, over its time.
        const double window = std::max<double>(settings.window.load(std::memory_order_relaxed), kMinVelocityStep);
        std::int32_t pick = -1;
        for (std::uint32_t k = 0; k < histCount_; ++k) {
            const std::uint32_t at = (histHead_ + kHistory - 1 - k) % kHistory;
            const double dt = static_cast<double>(time - histT_[at]) * ticksToSeconds;
            if (dt >= kMinVelocityStep) pick = static_cast<std::int32_t>(at);
            if (dt >= window) break;
        }
        if (pick >= 0) {
            const double dt = static_cast<double>(time - histT_[pick]) * ticksToSeconds;
            Quat d = q * conjugate(histQ_[pick]);
            if (d.w < 0.0f) d = {-d.x, -d.y, -d.z, -d.w};
            const Vec3 v{d.x, d.y, d.z};
            const float sn = length(v);
            Vec3 raw{};
            if (sn > 1e-7f) raw = v * (2.0f * std::atan2(sn, d.w) / (sn * static_cast<float>(dt)));
            const float maxRate = settings.maxRate.load(std::memory_order_relaxed);
            if (const float r = length(raw); r > maxRate) raw = raw * (maxRate / r);
            const float tau = settings.smoothing.load(std::memory_order_relaxed);
            const double step = histCount_ >= 2 ? static_cast<double>(time - newest) * ticksToSeconds : dt;
            const float a = tau > 0.0f ? 1.0f - std::exp(-static_cast<float>(step) / tau) : 1.0f;
            omega = omega + (raw - omega) * a;
        }
        histQ_[histHead_] = q;
        histT_[histHead_] = time;
        histHead_ = (histHead_ + 1) % kHistory;
        histCount_ = std::min(histCount_ + 1, kHistory);
    }
    const std::uint32_t s = seq_.load(std::memory_order_relaxed);
    seq_.store(s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    q_[0].store(q.x, std::memory_order_relaxed);
    q_[1].store(q.y, std::memory_order_relaxed);
    q_[2].store(q.z, std::memory_order_relaxed);
    q_[3].store(q.w, std::memory_order_relaxed);
    omega_[0].store(omega.x, std::memory_order_relaxed);
    omega_[1].store(omega.y, std::memory_order_relaxed);
    omega_[2].store(omega.z, std::memory_order_relaxed);
    time_.store(time, std::memory_order_relaxed);
    predictable_.store(predictable ? 1u : 0u, std::memory_order_relaxed);
    seq_.store(s + 2, std::memory_order_release);
    writing_.clear(std::memory_order_release);
}

bool HeadPoseChannel::read(HeadPoseSample& out) const noexcept {
    for (int attempt = 0; attempt < 4; ++attempt) {
        const std::uint32_t s = seq_.load(std::memory_order_acquire);
        if (s & 1u) continue;
        HeadPoseSample p;
        p.q = {q_[0].load(std::memory_order_relaxed), q_[1].load(std::memory_order_relaxed), q_[2].load(std::memory_order_relaxed),
               q_[3].load(std::memory_order_relaxed)};
        p.omega = {omega_[0].load(std::memory_order_relaxed), omega_[1].load(std::memory_order_relaxed), omega_[2].load(std::memory_order_relaxed)};
        p.time = time_.load(std::memory_order_relaxed);
        p.predictable = predictable_.load(std::memory_order_relaxed) != 0;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (seq_.load(std::memory_order_relaxed) == s) {
            out = p;
            return true;
        }
    }
    return false;
}

Quat predictOrientation(Quat q, Vec3 omega, float horizon, float maxAngle, float knee) noexcept {
    const float rate = length(omega);
    if (!(horizon > 0.0f) || !(rate > 1e-6f)) return q;
    const float gain = knee > 0.0f ? rate * rate / (rate * rate + knee * knee) : 1.0f;
    const float angle = std::min(rate * horizon * gain, maxAngle);
    const Vec3 axis = omega * (1.0f / rate);
    const float h = 0.5f * angle, s = std::sin(h);
    return normalized(Quat{axis.x * s, axis.y * s, axis.z * s, std::cos(h)} * q);
}

void HeadLatencyStats::record(float motionMs, float ageMs, float earMs, float predictionMs) noexcept {
    const auto relaxed = std::memory_order_relaxed;
    if (reset_.exchange(false, std::memory_order_acq_rel)) {
        for (auto& b : bins_) b.store(0, relaxed);
        count_.store(0, relaxed);
        sum_.store(0.0, relaxed);
        max_.store(0.0f, relaxed);
    }
    if (!std::isfinite(motionMs)) return;
    const float m = std::max(motionMs, 0.0f);
    const auto bin = std::min<std::uint32_t>(static_cast<std::uint32_t>(m / kBinMs), kBins - 1);
    bins_[bin].store(bins_[bin].load(relaxed) + 1, relaxed);  // One writer: no read-modify-write needed.
    sum_.store(sum_.load(relaxed) + m, relaxed);
    if (m > max_.load(relaxed)) max_.store(m, relaxed);
    last_.store(m, relaxed);
    age_.store(ageMs, relaxed);
    ear_.store(earMs, relaxed);
    prediction_.store(predictionMs, relaxed);
    count_.store(count_.load(relaxed) + 1, std::memory_order_release);
}

void HeadLatencyStats::read(ms_head_latency& out) const noexcept {
    const auto relaxed = std::memory_order_relaxed;
    out = ms_head_latency{};
    const std::uint64_t count = count_.load(std::memory_order_acquire);
    out.blocks = count;
    if (count == 0) return;
    out.last_ms = last_.load(relaxed);
    out.mean_ms = static_cast<float>(sum_.load(relaxed) / static_cast<double>(count));
    out.max_ms = max_.load(relaxed);
    out.pose_age_ms = age_.load(relaxed);
    out.render_to_ear_ms = ear_.load(relaxed);
    out.prediction_ms = prediction_.load(relaxed);
    // The bins may run a record ahead of count: the percentile is taken over the bins' own total.
    std::uint64_t total = 0;
    for (const auto& b : bins_) total += b.load(relaxed);
    const std::uint64_t target = (total * 95 + 99) / 100;
    std::uint64_t seen = 0;
    for (std::uint32_t i = 0; i < kBins; ++i) {
        seen += bins_[i].load(relaxed);
        if (seen >= target && target > 0) {
            out.p95_ms = std::min((static_cast<float>(i) + 1.0f) * kBinMs, out.max_ms);
            break;
        }
    }
}

}  // namespace mspatial::core
