// SPDX-License-Identifier: Apache-2.0
// Octave reflections against the implementation they replace. The reference below is the per-sample renderer the engine used until
// December 2026, copied unchanged apart from taking its taps as requests (delay in samples, gains with the bus product, encode gains)
// and one fix both now share: when the bank starts again after resting with no taps, its history and sections start from silence
// (the old renderer kept rows from before the rest, so returning taps replayed stale sound; the last check below shows it):
// a shared chain of 49 sections run one sample at a time into eight band lines, and each tap interpolating and weighting every band
// for every sample, then entering the ambisonic mix channel by channel. Both render the same random scenes: several sources into one
// mix, taps that appear, move, jump, change gain and direction, fade out and fault, silences that stop the bank, and resets, at every
// ambisonic order and block size the engine allows. Offline; no output device.
#include "core/Ambisonics.hpp"
#include "core/OctaveReflections.hpp"

#include <Accelerate/Accelerate.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <random>
#include <vector>

using namespace mspatial::core;

namespace {
int failures = 0;
void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "  ok" : "FAIL", what);
    if (!ok) ++failures;
}

constexpr unsigned kFrames = OctaveReflectionState::frames;
constexpr float kMaxTapLevel = 1e6f;

bool finiteBlock(const float *x, unsigned n) {
    float energy = 0;
    vDSP_svesq(x, 1, &energy, n);
    return std::isfinite(energy);
}

// The previous renderer.
struct Reference {
    Aligned<float> history;
    Biquad low[7][2], high[7][2], allpass[21];
    unsigned write{};
    bool stopped{}, clearOnResume{true};
    struct Tap {
        float delay{}, gain[8]{}, encode[16]{};
        bool active{};
    } taps[MS_MAX_REFLECTION_TAPS];

    explicit Reference(float rate) {
        history.reset(8ull * kFrames);
        unsigned compensation = 0;
        for (unsigned k = 0; k < 7; ++k) {
            const float hz = std::min(62.5f * std::pow(2.f, float(k) + .5f), .45f * rate);
            for (unsigned stage = 0; stage < 2; ++stage) {
                low[k][stage] = designLowpass(hz, .70710678f, rate);
                high[k][stage] = designHighpass(hz, .70710678f, rate);
            }
            for (unsigned j = k + 1; j < 7; ++j) {
                const float f = std::min(62.5f * std::pow(2.f, float(j) + .5f), .45f * rate);
                const Biquad lp = designLowpass(f, .70710678f, rate);
                allpass[compensation++] = {lp.a2, lp.a1, 1.f, lp.a1, lp.a2};
            }
        }
    }
    void clearBands() {
        std::fill_n(history.data(), 8ull * kFrames, 0.f);
        write = 0;
        for (auto &pair : low)
            for (auto &q : pair) q.clear();
        for (auto &pair : high)
            for (auto &q : pair) q.clear();
        for (auto &q : allpass) q.clear();
        stopped = false;
    }
    void reset() {
        clearBands();
        for (auto &tap : taps) tap = {};
    }
    unsigned render(const float *dry, const OctaveTapRequest *requests, unsigned count, unsigned B, unsigned channels, float *mix,
                    float *mixed) {
        bool active = count > 0;
        for (const auto &tap : taps) active = active || tap.active;
        if (!active) {
            stopped = true;
            return 0;
        }
        if (stopped && clearOnResume) clearBands();
        const auto section = [](Biquad &q, float x) {
            q.process(&x, 1);
            return x;
        };
        for (unsigned t = 0; t < B; ++t) {
            float rest = dry[t];
            unsigned compensation = 0;
            const unsigned at = (write + t) & (kFrames - 1);
            for (unsigned k = 0; k < 7; ++k) {
                float lowBand = section(low[k][1], section(low[k][0], rest));
                rest = section(high[k][1], section(high[k][0], rest));
                for (unsigned j = k + 1; j < 7; ++j) lowBand = section(allpass[compensation++], lowBand);
                history[std::size_t(k) * kFrames + at] = lowBand;
            }
            history[7ull * kFrames + at] = rest;
        }
        const float invB = 1.f / B;
        unsigned faults = 0;
        for (unsigned i = 0; i < MS_MAX_REFLECTION_TAPS; ++i) {
            auto &tap = taps[i];
            const bool used = i < count;
            if (!used && !tap.active) continue;
            float target[8]{}, encode[16]{};
            float delay = tap.delay;
            if (used) {
                const auto &input = requests[i];
                for (unsigned b = 0; b < 8; ++b) target[b] = input.gain[b];
                delay = input.delay;
                std::copy_n(input.encode, 16, encode);
            } else
                std::copy_n(tap.encode, 16, encode);
            if (!tap.active) {
                tap.delay = delay;
                std::copy_n(encode, 16, tap.encode);
                std::fill_n(tap.gain, 8, 0.f);
                tap.active = true;
            }
            for (unsigned t = 0; t < B; ++t) {
                const float progress = float(t) * invB, d = tap.delay + (delay - tap.delay) * progress;
                const float whole = std::ceil(d), fraction = whole - d;
                const unsigned a = (write + t + kFrames - unsigned(whole)) & (kFrames - 1), b = (a + 1) & (kFrames - 1);
                float sum = 0;
                for (unsigned k = 0; k < 8; ++k) {
                    const float *line = history.data() + std::size_t(k) * kFrames;
                    sum += (tap.gain[k] + (target[k] - tap.gain[k]) * progress) * (line[a] + fraction * (line[b] - line[a]));
                }
                mixed[t] = sum;
            }
            float peak = 0;
            vDSP_maxmgv(mixed, 1, &peak, B);
            if (!finiteBlock(mixed, B) || peak > kMaxTapLevel) {
                std::fill_n(mixed, B, 0.f);
                std::fill_n(target, 8, 0.f);
                ++faults;
            }
            for (unsigned c = 0; c < channels; ++c) {
                float *row = mix + std::size_t(c) * B;
                for (unsigned t = 0; t < B; ++t) row[t] += mixed[t] * (tap.encode[c] + (encode[c] - tap.encode[c]) * float(t) * invB);
            }
            tap.delay = delay;
            std::copy_n(target, 8, tap.gain);
            std::copy_n(encode, 16, tap.encode);
            if (!used) tap.active = false;
        }
        write = (write + B) & (kFrames - 1);
        return faults;
    }
};

struct Path {
    float delay{}, gain[8]{};
    Vec3 direction{0, 0, -1};
};

struct Source {
    std::unique_ptr<Reference> old;
    std::unique_ptr<OctaveReflectionState> now;
    Path paths[MS_MAX_REFLECTION_TAPS];
    unsigned count{};
    unsigned silent{};  // Blocks left with no taps at all.
    double phase{};
    float tone{};
};

struct Result {
    double worst{}, peak{1}, bankWorst{}, bankPeak{};  // worst and peak: the block where the difference is largest for its peak.
    unsigned blocks{}, faultsOld{}, faultsNew{}, faultMismatches{}, fallbacks{};
};

Vec3 randomDirection(std::mt19937 &rng) {
    std::normal_distribution<float> n(0.f, 1.f);
    return normalized(Vec3{n(rng), n(rng), n(rng)});
}

// One scene: sources rendering into one mix, old and new side by side, compared block by block.
Result scene(unsigned order, unsigned B, unsigned sourceCount, unsigned blocks, unsigned seed) {
    const float rate = 48000;
    const unsigned channels = (order + 1) * (order + 1);
    const float maxDelay = float(kFrames - B - 8);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> u(0.f, 1.f);
    std::vector<Source> sources(sourceCount);
    for (auto &s : sources) {
        s.old = std::make_unique<Reference>(rate);
        s.now = std::make_unique<OctaveReflectionState>();
        s.now->design(rate);
        s.old->reset();
        s.now->reset();
        s.tone = 40.f + 4000.f * u(rng) * u(rng);
    }
    std::vector<float> mixOld(16ull * B), mixNew(16ull * B), dry(B), mixed(B), work(OctaveReflectionState::workFloats(B));
    Result result;
    for (unsigned block = 0; block < blocks; ++block) {
        std::fill(mixOld.begin(), mixOld.end(), 0.f);
        std::fill(mixNew.begin(), mixNew.end(), 0.f);
        for (auto &s : sources) {
            // The source: tone, noise, the odd click, sometimes silence.
            const float level = u(rng) < .1f ? 0.f : .05f + u(rng);
            for (unsigned t = 0; t < B; ++t) {
                s.phase += 2 * M_PI * s.tone / rate;
                dry[t] = level * (.6f * float(std::sin(s.phase)) + .4f * (2 * u(rng) - 1));
            }
            if (u(rng) < .05f) dry[unsigned(u(rng) * B) % B] += 2.f;
            // The taps: some appear or end, most hold, some move, jump, change gain or direction.
            const float roll = u(rng);
            if (s.silent) {
                --s.silent;
                s.count = 0;
            } else if (roll < .02f) {
                s.silent = 1 + unsigned(u(rng) * 6);  // Long enough for every tap to fade and the bank to stop.
                s.count = 0;
            } else if (roll < .12f)
                s.count = std::min<unsigned>(MS_MAX_REFLECTION_TAPS, unsigned(u(rng) * (MS_MAX_REFLECTION_TAPS + 1)));
            if (u(rng) < .01f) {  // The slot moves to another source: both start from silence.
                s.old->reset();
                s.now->reset();
            }
            OctaveTapRequest requests[MS_MAX_REFLECTION_TAPS];
            for (unsigned i = 0; i < s.count; ++i) {
                Path &p = s.paths[i];
                if (p.delay == 0) p.delay = 1 + u(rng) * 3000;
                const float move = u(rng);
                if (move < .2f) p.delay += (2 * u(rng) - 1) * 3;
                else if (move < .23f) p.delay += (2 * u(rng) - 1) * 3000;  // Wider than two blocks: the direct reader.
                else if (move < .25f) p.delay = u(rng) * 3;                 // Against the lower clamp.
                p.delay = std::clamp(p.delay, 1.f, maxDelay);
                if (u(rng) < .3f)
                    for (float &g : p.gain) g = u(rng) < .1f ? 0.f : 1.5f * u(rng);
                if (u(rng) < .5f) p.direction = normalized(p.direction + randomDirection(rng) * .2f);
                OctaveTapRequest &r = requests[i];
                r.delay = p.delay;
                std::copy_n(p.gain, 8, r.gain);
                const float fault = u(rng);
                if (fault < .004f) r.gain[unsigned(u(rng) * 8) % 8] = 1e9f;  // Over the limit.
                else if (fault < .006f) r.gain[unsigned(u(rng) * 8) % 8] = std::numeric_limits<float>::infinity();
                std::fill_n(r.encode, 16, 0.f);
                encodeDirection(p.direction, order, r.encode);
            }
            for (unsigned i = s.count; i < MS_MAX_REFLECTION_TAPS; ++i)
                if (u(rng) < .05f) s.paths[i] = {};
            for (unsigned i = 0; i < s.count; ++i)
                result.fallbacks += s.now->taps[i].active &&
                                    std::abs(requests[i].delay - s.now->taps[i].delay) > float(3 * B);
            const unsigned faultsOld = s.old->render(dry.data(), requests, s.count, B, channels, mixOld.data(), mixed.data());
            const unsigned faultsNew = s.now->render(dry.data(), requests, s.count, B, channels, mixNew.data(), work.data());
            result.faultsOld += faultsOld;
            result.faultsNew += faultsNew;
            result.faultMismatches += faultsOld != faultsNew;
        }
        // Each block against its own peak (at least -60 dB): a block under a tap near the fault limit does not hide the others.
        double worst = 0, peak = 0;
        for (std::size_t i = 0; i < std::size_t(channels) * B; ++i) {
            worst = std::max(worst, double(std::abs(mixNew[i] - mixOld[i])));
            peak = std::max(peak, double(std::abs(mixOld[i])));
            if (!std::isfinite(mixNew[i]) || !std::isfinite(mixOld[i])) worst = std::numeric_limits<double>::infinity();
        }
        if (worst / std::max(peak, 1e-3) >= result.worst / std::max(result.peak, 1e-3)) {
            result.worst = worst;
            result.peak = peak;
        }
        ++result.blocks;
    }
    // The bank's bands, row by row against the band lines.
    for (auto &s : sources) {
        for (unsigned r = 0; r < kFrames; ++r)
            for (unsigned k = 0; k < 8; ++k) {
                const float a = s.old->history[std::size_t(k) * kFrames + r], b = s.now->history[std::size_t(r) * 8 + k];
                result.bankWorst = std::max(result.bankWorst, double(std::abs(a - b)));
                result.bankPeak = std::max(result.bankPeak, double(std::abs(a)));
            }
    }
    return result;
}
}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // Tolerance: the new path adds the same terms in another order (eight bands in pairs, sums before interpolation, each encode
    // term separately), so it may differ by rounding: a few float epsilons of the larger terms, here bounded at 2e-6 of the block's
    // peak (or of -60 dB in a quieter block).
    constexpr double tolerance = 2e-6;
    double worstRatio = 0, bankRatio = 0;
    unsigned faults = 0, fallbacks = 0;
    unsigned seed = 11;
    for (unsigned order : {1u, 2u, 3u})
        for (unsigned B : {64u, 128u, 256u, 512u}) {
            const Result r = scene(order, B, 5, 160000 / B, seed++);
            const double ratio = r.worst / std::max(r.peak, 1e-3), bank = r.bankWorst / std::max(r.bankPeak, 1e-30);
            worstRatio = std::max(worstRatio, ratio);
            bankRatio = std::max(bankRatio, bank);
            faults += r.faultsNew;
            fallbacks += r.fallbacks;
            std::printf("  order %u, %3u-frame blocks, %u blocks: mix worst %.3g in a block peaking at %.3g (%.3g of it); bands worst %.3g at %.3g; "
                        "faults %u/%u, %u mismatched; %u wide jumps\n",
                        order, B, r.blocks, r.worst, r.peak, ratio, r.bankWorst, r.bankPeak, r.faultsNew, r.faultsOld, r.faultMismatches,
                        r.fallbacks);
            check(r.faultMismatches == 0 && r.faultsNew == r.faultsOld, "the same taps fault in the same blocks");
            check(ratio <= tolerance, "every block of the mix agrees with the per-sample renderer within 2e-6 of its peak");
            check(bank <= 1e-6, "the bands agree with the shared chain");
        }
    std::printf("  worst mix difference %.3g of peak; bands %.3g of peak (%s); %u faults and %u wide jumps exercised\n", worstRatio, bankRatio,
                bankRatio == 0 ? "bit-identical" : "not bit-identical", faults, fallbacks);
    check(faults > 0 && fallbacks > 0, "faults and wide jumps were exercised");
    {
        // An infinite gain over a silent history makes every sample inf x 0, NaN, with no infinity to exceed the limit: the tap
        // must still be dropped, as the old renderer's finiteness check dropped it.
        OctaveReflectionState now;
        now.design(48000);
        Reference old(48000);
        old.reset();
        const unsigned B = 128;
        std::vector<float> silence(B, 0.f), mixNew(16 * B, 0.f), mixOld(16 * B, 0.f), mixed(B), work(OctaveReflectionState::workFloats(B));
        OctaveTapRequest tap{};
        tap.delay = 100;
        std::fill_n(tap.gain, 8, std::numeric_limits<float>::infinity());
        encodeDirection(Vec3{0, 0, -1}, 3, tap.encode);
        unsigned faultsNew = 0, faultsOld = 0;
        bool silent = true;
        for (unsigned block = 0; block < 4; ++block) {
            faultsNew += now.render(silence.data(), &tap, 1, B, 16, mixNew.data(), work.data());
            faultsOld += old.render(silence.data(), &tap, 1, B, 16, mixOld.data(), mixed.data());
        }
        for (unsigned i = 0; i < 16 * B; ++i) silent = silent && mixNew[i] == 0 && mixOld[i] == 0;
        std::printf("  an all-NaN tap: %u faults now, %u from the old renderer\n", faultsNew, faultsOld);
        check(faultsNew == 4 && faultsOld == 4 && silent, "a tap that is NaN throughout is dropped every block and never reaches the mix");
    }
    {
        // A tap hears a loud source, rests while the source falls silent, and returns: it must stay silent, where the old renderer
        // replayed the rows from before the rest.
        const unsigned B = 256;
        OctaveReflectionState now;
        now.design(48000);
        Reference old(48000);
        old.clearOnResume = false;
        old.reset();
        std::vector<float> loud(B), quiet(B, 0.f), mixNew(16 * B), mixOld(16 * B), mixed(B), work(OctaveReflectionState::workFloats(B));
        std::mt19937 rng(3);
        std::uniform_real_distribution<float> u(-1.f, 1.f);
        OctaveTapRequest tap{};
        tap.delay = 3000;
        std::fill_n(tap.gain, 8, 1.f);
        encodeDirection(Vec3{1, 0, 0}, 3, tap.encode);
        double heardNew = 0, heardOld = 0;
        for (unsigned block = 0; block < 60; ++block) {
            for (float &x : loud) x = u(rng);
            const bool playing = block < 20, tapped = block < 20 || block >= 30;
            std::fill(mixNew.begin(), mixNew.end(), 0.f);
            std::fill(mixOld.begin(), mixOld.end(), 0.f);
            now.render(playing ? loud.data() : quiet.data(), &tap, tapped ? 1 : 0, B, 16, mixNew.data(), work.data());
            old.render(playing ? loud.data() : quiet.data(), &tap, tapped ? 1 : 0, B, 16, mixOld.data(), mixed.data());
            if (block >= 30)
                for (unsigned i = 0; i < 16 * B; ++i) {
                    heardNew += double(mixNew[i]) * mixNew[i];
                    heardOld += double(mixOld[i]) * mixOld[i];
                }
        }
        std::printf("  energy after the rest: %.3g now, %.3g from the old renderer's stale rows\n", heardNew, heardOld);
        check(heardNew == 0 && heardOld > 1, "a tap returning after a rest starts from silence, not from rows written before it");
    }
    std::printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
    return failures ? 1 : 0;
}
