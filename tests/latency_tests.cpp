// Latency measurement tests: a chirp through a simulated speaker and room, found again.
#include "marathon_spatial/marathon_spatial_latency.h"

#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}
}  // namespace

int main() {
    constexpr float rate = 48000.0f;
    std::vector<float> chirp(24000);
    check(ms_latency_chirp(rate, 200.0f, 12000.0f, uint32_t(chirp.size()), chirp.data()) == MS_OK, "a chirp is made");
    for (const double delay : {0.0123, 0.0471, 0.1309}) {
        // The recording: the chirp delayed, through a small speaker (a 300 Hz high-pass and a 4 kHz resonance), a room echo, and noise.
        std::vector<float> rec(chirp.size() + 12000, 0.0f);
        const double d = delay * rate;
        const auto at = [&](double t) {
            const auto i = std::int64_t(std::floor(t));
            const double f = t - double(i);
            const auto get = [&](std::int64_t k) { return k >= 0 && k < std::int64_t(chirp.size()) ? double(chirp[std::size_t(k)]) : 0.0; };
            return get(i) * (1 - f) + get(i + 1) * f;
        };
        double hp = 0, last = 0, r1 = 0, r2 = 0;
        const double w = 2 * M_PI * 4000 / rate, rr = 0.97;
        std::mt19937 rng(int(delay * 1e4));
        std::normal_distribution<double> noise(0.0, 0.01);
        for (std::size_t n = 0; n < rec.size(); ++n) {
            double x = at(double(n) - d) + 0.4 * at(double(n) - d - 0.009 * rate);
            hp = 0.96 * (hp + x - last);
            last = x;
            const double y = hp + 0.3 * (2 * rr * std::cos(w) * r1 - rr * rr * r2);
            r2 = r1;
            r1 = y;
            rec[n] = float(0.2 * y + noise(rng));
        }
        float seconds = 0, confidence = 0;
        check(ms_latency_estimate(chirp.data(), uint32_t(chirp.size()), rec.data(), uint32_t(rec.size()), rate, 0.25f, &seconds, &confidence) == MS_OK,
              "the delay is estimated");
        std::printf("  set %.4f s, found %.5f s, confidence %.1f\n", delay, seconds, confidence);
        check(std::fabs(seconds - delay) < 0.0002, "within a fifth of a millisecond");
        check(confidence > 3, "with a clear peak, despite the echo");
    }
    std::vector<float> silent(30000, 0.0f);
    float s = 0, c = 0;
    check(ms_latency_estimate(chirp.data(), uint32_t(chirp.size()), silent.data(), uint32_t(silent.size()), rate, 0.25f, &s, &c) == MS_ERR_NOT_FOUND, "silence finds nothing");
    check(ms_latency_estimate(chirp.data(), uint32_t(chirp.size()), silent.data(), 100, rate, 0.25f, &s, &c) == MS_ERR_NOT_FOUND, "a short recording finds nothing");
    check(ms_latency_chirp(rate, 500.0f, 100.0f, 1000, chirp.data()) == MS_ERR_INVALID_ARGUMENT, "a backwards sweep is refused");
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
