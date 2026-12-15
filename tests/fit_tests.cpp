// SPDX-License-Identifier: Apache-2.0
// Offline fit/latency experiments. No output-device library is linked.
#include "core/Crosstalk.hpp"
#include "hrtf/HrtfSet.hpp"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <limits>
int main() {
    using namespace mspatial;
    hrtf::HrtfSet set;
    set.sampleRate = 48000;
    set.directions = 16;
    set.dirs.reset(48);
    set.delays.reset(32);
    constexpr double radius = .091, pi = 3.141592653589793;
    for (unsigned d = 0; d < 16; ++d) {
        const double angle = (25 + 7 * (d % 8)) * pi / 180;
        const double signedAngle = d < 8 ? angle : -angle;
        set.dirs[d * 3] = float(std::sin(signedAngle));
        set.dirs[d * 3 + 1] = 0;
        set.dirs[d * 3 + 2] = -float(std::cos(signedAngle));
        set.delays[d * 2] = 0;
        set.delays[d * 2 + 1] = float(hrtf::woodworthItdSeconds(angle, radius, 343) * set.sampleRate);
    }
    auto fit = hrtf::fitHeadRadiusFromItd(set);
    assert(fit.acceptedDirections == 16 && std::abs(fit.radius - radius) < 1e-6);
    // Gross invalid onset and an in-range outlier must not pull the median estimate.
    set.delays[1] = std::numeric_limits<float>::quiet_NaN();
    set.delays[3] *= 1.2f;
    fit = hrtf::fitHeadRadiusFromItd(set);
    assert(fit.acceptedDirections == 15 && std::abs(fit.radius - radius) < 1e-6);
    set.directions = 7;
    assert(hrtf::fitHeadRadiusFromItd(set).radius == 0);
    set.directions = 16;
    for (unsigned d = 8; d < 16; ++d)
        set.dirs[d * 3] *= -1;
    assert(hrtf::fitHeadRadiusFromItd(set).radius == 0); // A one-sided set cannot establish a bilateral fit.
    ms_crosstalk_params params;
    ms_crosstalk_params_default(&params);
    auto legacy = core::designCrosstalk(params, 48000, 128, 343);
    auto explicitLegacy = core::designCrosstalkWithDelay(params, 48000, 128, 343, 0);
    auto shorter = core::designCrosstalkWithDelay(params, 48000, 128, 343, 128);
    assert(legacy && explicitLegacy && shorter);
    assert(legacy->latencyFrames == 256 && shorter->latencyFrames == 128);
    for (unsigned s = 0; s < 2; ++s)
        for (unsigned c = 0; c < 2; ++c) {
            assert(legacy->impulse[s][c] == explicitLegacy->impulse[s][c]);
            for (float value : shorter->impulse[s][c])
                assert(std::isfinite(value));
        }
    assert(!core::designCrosstalkWithDelay(params, 48000, 128, 343, 513));
    const auto reference = core::evaluateCrosstalk(legacy.get(), params, 48000, 343);
    const auto candidate = core::evaluateCrosstalk(shorter.get(), params, 48000, 343);
    assert(std::isfinite(reference.meanDb) && std::isfinite(candidate.meanDb));
    std::printf("FIT: radius=%.6f m; legacy_delay=256 candidate_delay=128; separation legacy=%.3f dB candidate=%.3f dB "
                "change=%.3f dB. Candidate remains opt-in.\n",
                fit.radius, reference.meanDb, candidate.meanDb, candidate.meanDb - reference.meanDb);
}
