// SPDX-License-Identifier: Apache-2.0
// Offline fit/latency experiments. No output-device library is linked.
#include "core/Crosstalk.hpp"
#include "hrtf/HrtfSet.hpp"
#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <numeric>
#include <string>
#include <vector>
#include <cmath>
#include <cstdio>
#include <limits>
// Hold out directions from both fits, including outliers. The split uses only direction
// coordinates, never the measured delays or the order of entries in a pack.
static void measuredFits(const std::filesystem::path& bank) {
    using namespace mspatial::hrtf;
    unsigned improved = 0, fallbacks = 0;
    double legacyTotal = 0, robustTotal = 0;
    for (unsigned head = 3; head <= 20; ++head) {
        const auto file = bank / ("sadie2_h" + std::to_string(head) + ".mshrtf");
        ms_status status{};
        auto set = loadSet(file.c_str(), status);
        assert(set && status == MS_OK);
        std::vector<unsigned> order(set->directions);
        std::iota(order.begin(), order.end(), 0);
        const auto dir = [&](unsigned i) { return set->dirs.data() + i * 3; };
        std::sort(order.begin(), order.end(), [&](unsigned i, unsigned j) {
            return std::lexicographical_compare(dir(i), dir(i) + 3, dir(j), dir(j) + 3);
        });
        auto itd = [&](unsigned i) {
            return std::abs(double(set->delays[i * 2]) - set->delays[i * 2 + 1]) / set->sampleRate;
        };
        double oldError = 0, newError = 0;
        unsigned tested = 0;
        for (unsigned fold = 0; fold < 5; ++fold) {
            HrtfSet train;
            train.sampleRate = set->sampleRate;
            train.dirs.reset(order.size() * 3);
            train.delays.reset(order.size() * 2);
            double widest = 0;
            for (unsigned j = 0; j < order.size(); ++j) {
                if (j % 5 == fold) continue;
                unsigned i = order[j];
                std::copy_n(dir(i), 3, train.dirs.data() + 3 * train.directions);
                std::copy_n(set->delays.data() + 2 * i, 2, train.delays.data() + 2 * train.directions);
                ++train.directions;
                widest = std::max(widest, itd(i));
            }
            double original = std::clamp(widest * 343 / (M_PI_2 + 1), .06, .12);
            auto fit = fitHeadRadiusFromItd(train);
            if (!fit.radius) ++fallbacks;
            double candidate = fit.radius ? fit.radius : original;
            for (unsigned j = fold; j < order.size(); j += 5) {
                unsigned i = order[j];
                auto v = dir(i);
                if (std::abs(v[1]) > std::sin(20 * M_PI / 180)) continue;
                double angle = std::atan2(std::abs(v[0]), std::abs(v[2]));
                oldError += std::abs(woodworthItdSeconds(angle, original, 343) - itd(i));
                newError += std::abs(woodworthItdSeconds(angle, candidate, 343) - itd(i));
                ++tested;
            }
        }
        assert(tested && std::isfinite(oldError) && std::isfinite(newError));
        oldError *= 1e6 / tested;
        newError *= 1e6 / tested;
        legacyTotal += oldError;
        robustTotal += newError;
        improved += newError < oldError;
        std::printf("H%u, %u held-out ITDs, mean absolute error legacy %.2f us robust %.2f us\n", head, tested, oldError, newError);
    }
    assert(robustTotal < legacyTotal && improved > 9);
    std::printf("18 heads, 5 folds, %u fallback folds, %u heads improved, equal-head MAE legacy %.2f us robust %.2f us\n",
                fallbacks, improved, legacyTotal / 18, robustTotal / 18);
}
int main() {
    if (const char* bank = std::getenv("MS_HRTF_BANK")) measuredFits(bank);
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
