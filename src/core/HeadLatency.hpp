// Head tracking latency: the pose with its sensor time, carried to the render side without a lock; prediction of the orientation
// forward to when the sound reaches the ear; and the motion-to-sound statistics the render side keeps per block.
#pragma once

#include "Common.hpp"

#include <atomic>
#include <cstdint>

struct ms_head_latency;

namespace mspatial::core {

// One head pose as the render side sees it: the orientation (head to listener), the angular velocity in listener axes (rad/s)
// estimated from the poses before it, and the host time (mach_absolute_time ticks) its sensor measured it at. time 0: untimed.
struct HeadPoseSample {
    Quat q;
    Vec3 omega;
    std::uint64_t time{};
    bool predictable{};
};

// Prediction settings, read by both sides. Seconds and radians.
struct HeadPredictionSettings {
    std::atomic<bool> enabled{true};
    std::atomic<float> maxHorizon{0.1f};
    std::atomic<float> maxRate{10.4719755f};  // 600 degrees per second
    std::atomic<float> smoothing{0.008f};
    std::atomic<float> window{0.02f};  // The velocity is the turn since the newest pose at least this old.
    std::atomic<float> knee{0.5235988f};  // 30 degrees per second: slower turns are extrapolated less, (r / knee)^2 / (1 + (r / knee)^2).
};

// A single-slot sequence lock. Writers (control side, any thread) are serialised by a flag they spin on; the reader (render side)
// never waits: it retries a few times and otherwise keeps the pose it had.
class HeadPoseChannel {
public:
    // q head to listener. time 0 is an untimed pose: no velocity, no prediction, not counted in the statistics. predictable false
    // keeps the pose timed for the statistics but never extrapolated (the untimestamped legacy setter).
    void write(Quat q, std::uint64_t time, bool predictable, double ticksToSeconds, const HeadPredictionSettings& settings) noexcept;
    bool read(HeadPoseSample& out) const noexcept;

private:
    std::atomic<std::uint32_t> seq_{0};
    std::atomic<float> q_[4]{0.0f, 0.0f, 0.0f, 1.0f};
    std::atomic<float> omega_[3]{};
    std::atomic<std::uint64_t> time_{0};
    std::atomic<std::uint32_t> predictable_{0};
    std::atomic_flag writing_ = ATOMIC_FLAG_INIT;
    // Writer side only, under writing_: the last poses (a ring), and the velocity.
    static constexpr std::uint32_t kHistory = 32;
    Quat histQ_[kHistory];
    std::uint64_t histT_[kHistory]{};
    std::uint32_t histCount_{}, histHead_{};
    Vec3 omega{};
};

// The orientation q turned on by omega for horizon seconds, the angle held to maxAngle radians. Below knee rad/s (0 none) the turn is
// scaled down by r^2 / (r^2 + knee^2), so the velocity a still head's sensor jitter makes is not extrapolated into wobble.
Quat predictOrientation(Quat q, Vec3 omega, float horizon, float maxAngle, float knee = 0.0f) noexcept;

// Motion-to-sound statistics. One writer (the render side); readers anywhere, lock-free. A histogram of 0.25 ms bins to 256 ms gives
// the 95th percentile; a reset requested from any thread is applied by the writer at its next record.
class HeadLatencyStats {
public:
    static constexpr std::uint32_t kBins = 1024;
    static constexpr float kBinMs = 0.25f;
    void record(float motionMs, float ageMs, float earMs, float predictionMs) noexcept;
    void requestReset() noexcept { reset_.store(true, std::memory_order_release); }
    void read(ms_head_latency& out) const noexcept;

private:
    std::atomic<std::uint32_t> bins_[kBins]{};
    std::atomic<std::uint64_t> count_{0};
    std::atomic<double> sum_{0.0};
    std::atomic<float> last_{0.0f}, max_{0.0f}, age_{0.0f}, ear_{0.0f}, prediction_{0.0f};
    std::atomic<bool> reset_{false};
};

}  // namespace mspatial::core
