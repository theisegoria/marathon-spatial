// SPDX-License-Identifier: Apache-2.0
// Eight-band (octave) early reflections of one source: its crossover bank, its band history and its taps.
//
// The bank splits the source's dry signal at seven Linkwitz-Riley crossovers (two second-order Butterworth sections each, at
// 62.5 Hz x 2^(k + 1/2)) into bands centred on 62.5 Hz to 8 kHz, and passes each band below the last crossover through the
// second-order allpasses of the crossovers above it, so the bands sum to one allpass. Written as one shared chain that is 49
// sections, evaluated one sample at a time. Here it runs as two four-lane cascades. The high cascade holds bands 4 to 7, each lane its
// band's whole chain: the high halves of the crossovers below it, then its own low half and allpasses (14 sections, the shorter
// chains padded with pass-through sections at the end). Its first eight sections are the same in every lane, so after sections 2, 4
// and 6 any lane holds the signal above crossovers 1, 2 and 3, which is what bands 1, 2 and 3 start from. The low cascade takes the dry
// signal and those three into its lanes and runs only what follows: each band's low half and allpasses (8 sections, padded at the end).
// Every lane does the shared chain's arithmetic, in its order, on the same numbers, so the bands are the same numbers as before. The
// bank works through the block four samples at a time, section by section, and writes one row of eight bands per sample.
//
// A tap's signal is linear in the rows it reads, so it reads gain-weighted sums of rows (each row's eight bands times the tap's gains)
// and interpolates those at its fractional delay, instead of interpolating eight bands and summing them. Delay and gains glide linearly
// over the block exactly as before; the gain glide is the sum with the starting gains plus the progress through the block times the
// sum with their change. Only the order of the additions differs, so a tap agrees with the band-by-band sum to rounding. Its peak is
// taken on the way: a tap whose block is not finite or exceeds the limit is dropped for that block and restarts from silence.
//
// The taps then enter the ambisonic mix together: each channel adds every tap's signal times its encode gain, and while the direction
// moves also the signal times the progress through the block times the change of gain (the same glide, written as two terms). All
// channels of four samples stay in registers across the taps, so the mix is read and written once per block instead of once per tap.
//
// Control thread: design() and allocation. Render thread: everything else, with no allocation.
#pragma once
#include "Common.hpp"
#include "Dsp.hpp"
#include "marathon_spatial/marathon_spatial.h"

#include <arm_neon.h>

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace mspatial::core {

// What a tap slot is asked to do over one block: arrive this many samples after the source's own signal (already within the
// history), with these band gains (the bus product applied), from the direction this ambisonic encode describes (zero past the order).
struct OctaveTapRequest {
    float delay;
    float gain[MS_REFLECTION_OCTAVE_BANDS];
    float encode[16];
};

struct OctaveReflectionState {
    static constexpr unsigned bands = MS_REFLECTION_OCTAVE_BANDS, frames = 8192, lowSections = 8, highSections = 14;
    static constexpr float maxTapLevel = 1e6f;  // Far above any mix, and 64 taps at this level cannot overflow it.

    struct Section {  // Per lane: y = b0 x + s1; s1 = s2 + (b1 x - a1 y); s2 = b2 x - a2 y, with na = -a.
        float32x4_t b0, b1, b2, na1, na2;
    };
    struct SectionState {
        float32x4_t s1, s2;
    };
    struct Tap {
        float delay{}, gain[bands]{}, encode[16]{};
        bool active{};
    };

    Section low[lowSections]{}, high[highSections]{};  // Lanes: bands 0 to 3 from their inputs on, bands 4 to 7 from the dry signal.
    SectionState lowState[lowSections]{}, highState[highSections]{};
    Aligned<float> history;  // frames rows of eight bands.
    std::uint32_t write{};
    bool stopped{};  // The bank has stopped with the last tap, so the history no longer follows the source.
    Tap taps[MS_MAX_REFLECTION_TAPS]{};

    // The crossovers, compensation allpasses and lanes. Allocates the history.
    void design(float rate) {
        history.reset(std::size_t(frames) * bands);
        Biquad lowpass[7][2], highpass[7][2], allpass[7][7];  // allpass[k][j]: the allpass of crossover j, for a band below it.
        for (unsigned k = 0; k < 7; ++k) {
            const float hz = std::min(62.5f * std::pow(2.f, float(k) + .5f), .45f * rate);
            for (unsigned stage = 0; stage < 2; ++stage) {
                lowpass[k][stage] = designLowpass(hz, .70710678f, rate);
                highpass[k][stage] = designHighpass(hz, .70710678f, rate);
            }
            for (unsigned j = k + 1; j < 7; ++j) {
                const float f = std::min(62.5f * std::pow(2.f, float(j) + .5f), .45f * rate);
                const Biquad lp = designLowpass(f, .70710678f, rate);
                allpass[k][j] = {lp.a2, lp.a1, 1.f, lp.a1, lp.a2};
            }
        }
        // A band's chain: the high halves of the crossovers below it (with high), its own low half, then the allpasses above it.
        const auto chain = [&](unsigned band, bool high, Biquad *out) {
            unsigned n = 0;
            for (unsigned k = 0; high && k < std::min(band, 7u); ++k)
                for (unsigned stage = 0; stage < 2; ++stage) out[n++] = highpass[k][stage];
            if (band < 7) {
                for (unsigned stage = 0; stage < 2; ++stage) out[n++] = lowpass[band][stage];
                for (unsigned j = band + 1; j < 7; ++j) out[n++] = allpass[band][j];
            }
            return n;
        };
        const auto lanes = [&](unsigned first, bool high, Section *sections, unsigned count) {
            float b0[highSections][4], b1[highSections][4], b2[highSections][4], na1[highSections][4], na2[highSections][4];
            for (unsigned lane = 0; lane < 4; ++lane) {
                Biquad sequence[highSections];
                const unsigned n = chain(first + lane, high, sequence);
                for (unsigned s = 0; s < count; ++s) {
                    const Biquad q = s < n ? sequence[s] : Biquad{};  // Pass-through: y = x, and its state stays zero.
                    b0[s][lane] = q.b0;
                    b1[s][lane] = q.b1;
                    b2[s][lane] = q.b2;
                    na1[s][lane] = -q.a1;
                    na2[s][lane] = -q.a2;
                }
            }
            for (unsigned s = 0; s < count; ++s)
                sections[s] = {vld1q_f32(b0[s]), vld1q_f32(b1[s]), vld1q_f32(b2[s]), vld1q_f32(na1[s]), vld1q_f32(na2[s])};
        };
        lanes(0, false, low, lowSections);
        lanes(4, true, high, highSections);
        reset();
    }

    // Silence: the history and the bank.
    void clearBands() noexcept {
        std::fill_n(history.data(), std::size_t(frames) * bands, 0.f);
        write = 0;
        for (auto &s : lowState) s = {vdupq_n_f32(0), vdupq_n_f32(0)};
        for (auto &s : highState) s = {vdupq_n_f32(0), vdupq_n_f32(0)};
        stopped = false;
    }

    // Silence: the history, the bank and every tap.
    void reset() noexcept {
        clearBands();
        for (auto &tap : taps) tap = {};
    }

    bool anyActive() const noexcept {
        for (const auto &tap : taps)
            if (tap.active) return true;
        return false;
    }

    // True when no tap is asked for or still fading: the bank rests this block, and starts again from silence.
    bool rest(unsigned count) noexcept {
        if (count || anyActive()) return false;
        stopped = true;
        return true;
    }

    // Four samples through count sections. The arithmetic and its order are the scalar section's (Biquad::process).
    template <unsigned count>
    static inline void cascade(const Section *section, SectionState *state, float32x4_t (&x)[4]) noexcept {
        for (unsigned j = 0; j < count; ++j) {
            const Section &c = section[j];
            float32x4_t s1 = state[j].s1, s2 = state[j].s2;
            for (unsigned n = 0; n < 4; ++n) {
                const float32x4_t in = x[n], y = vfmaq_f32(s1, c.b0, in);
                s1 = vaddq_f32(s2, vfmaq_f32(vmulq_f32(y, c.na1), c.b1, in));
                s2 = vfmaq_f32(vmulq_f32(y, c.na2), c.b2, in);
                x[n] = y;
            }
            state[j] = {s1, s2};
        }
    }

    // Two independent cascades of the same length, one section of each in turn, so both are in flight together.
    template <unsigned count>
    static inline void cascades(const Section *sectionA, SectionState *stateA, float32x4_t (&a)[4], const Section *sectionB,
                                SectionState *stateB, float32x4_t (&b)[4]) noexcept {
        for (unsigned j = 0; j < count; ++j) {
            cascade<1>(sectionA + j, stateA + j, a);
            cascade<1>(sectionB + j, stateB + j, b);
        }
    }

    // The bank over one block: rows write to write + B - 1.
    void filter(const float *dry, unsigned B) noexcept {
        float *rows = history.data();
        for (unsigned t = 0; t < B; t += 4) {
            float32x4_t lowX[4], highX[4];
            for (unsigned n = 0; n < 4; ++n) lowX[n] = highX[n] = vdupq_n_f32(dry[t + n]);
            cascade<2>(high, highState, highX);
            for (unsigned n = 0; n < 4; ++n) lowX[n] = vcopyq_laneq_f32(lowX[n], 1, highX[n], 0);  // Above crossover 1: band 1's input.
            cascade<2>(high + 2, highState + 2, highX);
            for (unsigned n = 0; n < 4; ++n) lowX[n] = vcopyq_laneq_f32(lowX[n], 2, highX[n], 0);
            cascade<2>(high + 4, highState + 4, highX);
            for (unsigned n = 0; n < 4; ++n) lowX[n] = vcopyq_laneq_f32(lowX[n], 3, highX[n], 0);
            cascades<lowSections>(low, lowState, lowX, high + 6, highState + 6, highX);
            for (unsigned n = 0; n < 4; ++n) {
                float *row = rows + std::size_t((write + t + n) & (frames - 1)) * bands;
                vst1q_f32(row, lowX[n]);
                vst1q_f32(row + 4, highX[n]);
            }
        }
    }

    // One sample of a tap: the two rows around its delay, interpolated, weighted by its gains and summed across lanes, left as four
    // partial sums. n is the sample within the group of four whose fractions and progress the vectors hold.
    template <int n, bool glide>
    static inline float32x4_t tapSample(const float *rows, uint32x4_t a, uint32x4_t b, float32x4_t fraction, float32x4_t progress,
                                        float32x4_t g0, float32x4_t g1, float32x4_t d0, float32x4_t d1) noexcept {
        const float *ra = rows + std::size_t(vgetq_lane_u32(a, n)) * bands, *rb = rows + std::size_t(vgetq_lane_u32(b, n)) * bands;
        const float32x4_t a0 = vld1q_f32(ra), a1 = vld1q_f32(ra + 4);
        const float32x4_t i0 = vfmaq_laneq_f32(a0, vsubq_f32(vld1q_f32(rb), a0), fraction, n);
        const float32x4_t i1 = vfmaq_laneq_f32(a1, vsubq_f32(vld1q_f32(rb + 4), a1), fraction, n);
        if constexpr (glide) {
            g0 = vfmaq_laneq_f32(g0, d0, progress, n);
            g1 = vfmaq_laneq_f32(g1, d1, progress, n);
        }
        return vfmaq_f32(vmulq_f32(i0, g0), i1, g1);
    }

    // A tap's signal over one block, written to out, each sample's two rows read and weighted band by band: the reader for a delay
    // that jumps further than two blocks. Returns its largest magnitude, NaN if any sample is NaN (FMAX and FMAXV keep a NaN, where
    // FMAXNM would drop it). The other readers return the same.
    template <bool glide>
    float readTap(const Tap &tap, float delay, const float *gain, unsigned B, float *out) const noexcept {
        const float *rows = history.data();
        const float32x4_t invB = vdupq_n_f32(1.f / float(B)), from = vdupq_n_f32(tap.delay), change = vdupq_n_f32(delay - tap.delay);
        const float32x4_t g0 = vld1q_f32(tap.gain), g1 = vld1q_f32(tap.gain + 4);
        const float32x4_t d0 = vsubq_f32(vld1q_f32(gain), g0), d1 = vsubq_f32(vld1q_f32(gain + 4), g1);
        const uint32x4_t mask = vdupq_n_u32(frames - 1), one = vdupq_n_u32(1), base = vdupq_n_u32(write + frames);
        const uint32_t first[4] = {0, 1, 2, 3};
        uint32x4_t index = vld1q_u32(first);
        float32x4_t peak = vdupq_n_f32(0);
        for (unsigned t = 0; t < B; t += 4) {
            const float32x4_t progress = vmulq_f32(vcvtq_f32_u32(index), invB), d = vfmaq_f32(from, change, progress);
            const float32x4_t whole = vrndpq_f32(d), fraction = vsubq_f32(whole, d);
            const uint32x4_t a = vandq_u32(vsubq_u32(vaddq_u32(base, index), vcvtq_u32_f32(whole)), mask);
            const uint32x4_t b = vandq_u32(vaddq_u32(a, one), mask);
            const float32x4_t p0 = tapSample<0, glide>(rows, a, b, fraction, progress, g0, g1, d0, d1);
            const float32x4_t p1 = tapSample<1, glide>(rows, a, b, fraction, progress, g0, g1, d0, d1);
            const float32x4_t p2 = tapSample<2, glide>(rows, a, b, fraction, progress, g0, g1, d0, d1);
            const float32x4_t p3 = tapSample<3, glide>(rows, a, b, fraction, progress, g0, g1, d0, d1);
            const float32x4_t sum = vpaddq_f32(vpaddq_f32(p0, p1), vpaddq_f32(p2, p3));
            vst1q_f32(out + t, sum);
            peak = vmaxq_f32(peak, vabsq_f32(sum));  // FMAX keeps a NaN.
            index = vaddq_u32(index, vdupq_n_u32(4));
        }
        return vmaxvq_f32(peak);
    }

    // Scratch the readers need beside the tap signals: two runs of row sums.
    static constexpr std::size_t scratchFloats(unsigned B) noexcept { return 4ull * B + 16; }
    // What render's work buffer must hold: a block per tap slot, then the readers' scratch.
    static constexpr std::size_t workFloats(unsigned B) noexcept { return std::size_t(MS_MAX_REFLECTION_TAPS) * B + scratchFloats(B); }

    // Gain-weighted band sums of rows first, first + 1, ... (count a multiple of four), wrapping in the history. A tap's signal is
    // linear in the rows it reads, so it can interpolate these sums instead of interpolating eight bands and then summing them.
    void sums(std::uint32_t first, unsigned count, float32x4_t g0, float32x4_t g1, float *out) const noexcept {
        const float *rows = history.data();
        for (unsigned r = 0; r < count; r += 4) {
            float32x4_t q[4];
            for (unsigned n = 0; n < 4; ++n) {
                const float *row = rows + std::size_t((first + r + n) & (frames - 1)) * bands;
                q[n] = vfmaq_f32(vmulq_f32(vld1q_f32(row), g0), vld1q_f32(row + 4), g1);
            }
            vst1q_f32(out + r, vpaddq_f32(vpaddq_f32(q[0], q[1]), vpaddq_f32(q[2], q[3])));
        }
    }

    // A tap whose delay holds over the block: sample t interpolates rows first + t and first + t + 1 at one fraction. The gains glide
    // as sum(g) + progress x sum(change of g), each a run of row sums.
    template <bool glide>
    float readFixed(const Tap &tap, const float *gain, unsigned B, float *out, float *scratch) const noexcept {
        const float whole = std::ceil(tap.delay);
        const std::uint32_t first = write + frames - std::uint32_t(whole);
        const float32x4_t fraction = vdupq_n_f32(whole - tap.delay), invB = vdupq_n_f32(1.f / float(B));
        const float32x4_t g0 = vld1q_f32(tap.gain), g1 = vld1q_f32(tap.gain + 4);
        float *level = scratch, *change = scratch + B + 4;
        sums(first, B + 4, g0, g1, level);
        if constexpr (glide) sums(first, B + 4, vsubq_f32(vld1q_f32(gain), g0), vsubq_f32(vld1q_f32(gain + 4), g1), change);
        const float positions[4] = {0, 1, 2, 3};
        float32x4_t position = vld1q_f32(positions), peak = vdupq_n_f32(0);
        for (unsigned t = 0; t < B; t += 4) {
            float32x4_t a = vld1q_f32(level + t), b = vld1q_f32(level + t + 1);
            if constexpr (glide) {
                const float32x4_t progress = vmulq_f32(position, invB);
                a = vfmaq_f32(a, vld1q_f32(change + t), progress);
                b = vfmaq_f32(b, vld1q_f32(change + t + 1), progress);
                position = vaddq_f32(position, vdupq_n_f32(4));
            }
            const float32x4_t sum = vfmaq_f32(a, vsubq_f32(b, a), fraction);
            vst1q_f32(out + t, sum);
            peak = vmaxq_f32(peak, vabsq_f32(sum));  // FMAX keeps a NaN.
        }
        return vmaxvq_f32(peak);
    }

    // Two neighbouring row sums for each of four samples: run[offset] and run[offset + 1], split into the earlier and the later.
    static inline void pairs(const float *run, uint32x4_t offset, float32x4_t &a, float32x4_t &b) noexcept {
        const float32x4_t q01 = vcombine_f32(vld1_f32(run + vgetq_lane_u32(offset, 0)), vld1_f32(run + vgetq_lane_u32(offset, 1)));
        const float32x4_t q23 = vcombine_f32(vld1_f32(run + vgetq_lane_u32(offset, 2)), vld1_f32(run + vgetq_lane_u32(offset, 3)));
        a = vuzp1q_f32(q01, q23);
        b = vuzp2q_f32(q01, q23);
    }

    // A tap whose delay moves over the block. Each sample's rows and fraction are found as readTap finds them; the rows they span
    // are summed once, and each sample interpolates its two sums, read in one piece for four samples whose rows follow one another
    // (all but the few where the delay's whole part steps). A jump wider than two blocks reads every sample's rows directly instead.
    template <bool glide>
    float readMoving(const Tap &tap, float delay, const float *gain, unsigned B, float *out, float *scratch) const noexcept {
        // Sample t reads rows A(t) and A(t) + 1, A(t) = write + frames + t - ceil(d(t)), d(t) = delay + change t / B rounded once. d is
        // within a thousandth of a sample of the straight line through its ends (the history is shorter than 8192 samples), so A(t)
        // is within a row of the line through A's ends: rows from two below the smaller end to three above the larger hold every row.
        const float invB = 1.f / float(B), change = delay - tap.delay;
        const auto rowAt = [&](unsigned t) {
            return write + frames + t - std::uint32_t(std::ceil(std::fma(change, float(t) * invB, tap.delay)));
        };
        const std::uint32_t ends[2] = {rowAt(0), rowAt(B - 1)}, first = std::min(ends[0], ends[1]) - 2;
        const std::uint32_t span = std::max(ends[0], ends[1]) + 4 - first;
        if (span > 2 * B + 8) return readTap<glide>(tap, delay, gain, B, out);
        const float32x4_t g0 = vld1q_f32(tap.gain), g1 = vld1q_f32(tap.gain + 4);
        float *level = scratch, *moving = scratch + 2 * B + 8;
        sums(first, (span + 3) & ~3u, g0, g1, level);
        if constexpr (glide) sums(first, (span + 3) & ~3u, vsubq_f32(vld1q_f32(gain), g0), vsubq_f32(vld1q_f32(gain + 4), g1), moving);
        const float32x4_t scale = vdupq_n_f32(invB), from = vdupq_n_f32(tap.delay), move = vdupq_n_f32(change);
        const uint32x4_t base = vdupq_n_u32(write + frames - first);
        const std::uint32_t steps[4] = {0, 1, 2, 3};
        const uint32x4_t step = vld1q_u32(steps);
        uint32x4_t index = step;
        float32x4_t peak = vdupq_n_f32(0);
        for (unsigned t = 0; t < B; t += 4) {
            const float32x4_t progress = vmulq_f32(vcvtq_f32_u32(index), scale), d = vfmaq_f32(from, move, progress);
            const float32x4_t whole = vrndpq_f32(d), fraction = vsubq_f32(whole, d);
            const uint32x4_t offset = vsubq_u32(vaddq_u32(base, index), vcvtq_u32_f32(whole));  // A(t) - first.
            const std::uint32_t at = vgetq_lane_u32(offset, 0);
            const bool together = vminvq_u32(vceqq_u32(offset, vaddq_u32(vdupq_n_u32(at), step))) != 0;
            float32x4_t a, b;
            if (together) {
                a = vld1q_f32(level + at);
                b = vld1q_f32(level + at + 1);
            } else
                pairs(level, offset, a, b);
            if constexpr (glide) {
                float32x4_t ca, cb;
                if (together) {
                    ca = vld1q_f32(moving + at);
                    cb = vld1q_f32(moving + at + 1);
                } else
                    pairs(moving, offset, ca, cb);
                a = vfmaq_f32(a, ca, progress);
                b = vfmaq_f32(b, cb, progress);
            }
            const float32x4_t sum = vfmaq_f32(a, vsubq_f32(b, a), fraction);
            vst1q_f32(out + t, sum);
            peak = vmaxq_f32(peak, vabsq_f32(sum));
            index = vaddq_u32(index, vdupq_n_u32(4));
        }
        return vmaxvq_f32(peak);
    }

    struct Term {
        const float *signal;
        float32x4_t from[4], step[4];  // Encode gains at the block's start and their change over it, four channels a vector.
        bool glide;
    };

    // mix[c][t] += sum over terms of signal[t] (from[c] + step[c] t / B), for exactly `channels` channels (4, 9 or 16). Four samples of
    // every channel stay in registers across all the terms.
    template <unsigned channels>
    static void encode(const Term *terms, unsigned termCount, unsigned B, float *mix) noexcept {
        constexpr unsigned groups = (channels + 3) / 4;
        const float32x4_t invB = vdupq_n_f32(1.f / float(B));
        const float first[4] = {0, 1, 2, 3};
        float32x4_t position = vld1q_f32(first);
        for (unsigned t = 0; t < B; t += 4) {
            float32x4_t acc[groups * 4];
            for (unsigned c = 0; c < groups * 4; ++c) acc[c] = c < channels ? vld1q_f32(mix + std::size_t(c) * B + t) : vdupq_n_f32(0);
            const float32x4_t progress = vmulq_f32(position, invB);
            for (unsigned i = 0; i < termCount; ++i) {
                const Term &term = terms[i];
                const float32x4_t x = vld1q_f32(term.signal + t);
                for (unsigned g = 0; g < groups; ++g) {
                    acc[4 * g + 0] = vfmaq_laneq_f32(acc[4 * g + 0], x, term.from[g], 0);
                    acc[4 * g + 1] = vfmaq_laneq_f32(acc[4 * g + 1], x, term.from[g], 1);
                    acc[4 * g + 2] = vfmaq_laneq_f32(acc[4 * g + 2], x, term.from[g], 2);
                    acc[4 * g + 3] = vfmaq_laneq_f32(acc[4 * g + 3], x, term.from[g], 3);
                }
                if (term.glide) {
                    const float32x4_t moving = vmulq_f32(x, progress);
                    for (unsigned g = 0; g < groups; ++g) {
                        acc[4 * g + 0] = vfmaq_laneq_f32(acc[4 * g + 0], moving, term.step[g], 0);
                        acc[4 * g + 1] = vfmaq_laneq_f32(acc[4 * g + 1], moving, term.step[g], 1);
                        acc[4 * g + 2] = vfmaq_laneq_f32(acc[4 * g + 2], moving, term.step[g], 2);
                        acc[4 * g + 3] = vfmaq_laneq_f32(acc[4 * g + 3], moving, term.step[g], 3);
                    }
                }
            }
            for (unsigned c = 0; c < channels; ++c) vst1q_f32(mix + std::size_t(c) * B + t, acc[c]);
            position = vaddq_f32(position, vdupq_n_f32(4));
        }
    }

    // One block. requests[i] for slots below count; active slots past it fade out. The bank runs only while some tap is in use, and
    // starts again from silence after a rest. The taps add into mix, channels rows of B (4, 9 or 16 channels). work holds
    // workFloats(B) floats. Returns the taps dropped for a non-finite or excessive block.
    unsigned render(const float *dry, const OctaveTapRequest *requests, unsigned count, unsigned B, unsigned channels, float *mix,
                    float *work) noexcept {
        if (rest(count)) return 0;
        // The rows from before a rest hold what the source played then, not what it has played since: taps that start again
        // start from silence (cleared once, 256 KiB), not from a stale echo.
        if (stopped) clearBands();
        filter(dry, B);
        Term terms[MS_MAX_REFLECTION_TAPS];
        unsigned termCount = 0, faults = 0;
        for (unsigned i = 0; i < MS_MAX_REFLECTION_TAPS; ++i) {
            Tap &tap = taps[i];
            const bool used = i < count;
            if (!used && !tap.active) continue;
            float gain[bands]{}, encodeTo[16];
            float delay = tap.delay;
            if (used) {
                const OctaveTapRequest &r = requests[i];
                std::copy_n(r.gain, bands, gain);
                std::copy_n(r.encode, 16, encodeTo);
                delay = r.delay;
            } else
                std::copy_n(tap.encode, 16, encodeTo);
            if (!tap.active) {  // A new path starts at its own delay and direction, silently.
                tap.delay = delay;
                std::copy_n(encodeTo, 16, tap.encode);
                std::fill_n(tap.gain, bands, 0.f);
                tap.active = true;
            }
            bool glide = false;
            for (unsigned b = 0; b < bands; ++b) glide = glide || gain[b] != tap.gain[b];
            float *signal = work + std::size_t(termCount) * B;
            float *scratch = work + std::size_t(MS_MAX_REFLECTION_TAPS) * B;
            const float peak = delay != tap.delay ? (glide ? readMoving<true>(tap, delay, gain, B, signal, scratch)
                                                           : readMoving<false>(tap, delay, gain, B, signal, scratch))
                                                  : (glide ? readFixed<true>(tap, gain, B, signal, scratch)
                                                           : readFixed<false>(tap, gain, B, signal, scratch));
            if (!(peak <= maxTapLevel)) {  // The shared mix only takes a tap that is finite and within the limit.
                std::fill_n(gain, bands, 0.f);
                ++faults;
            } else {
                Term &term = terms[termCount++];
                term.signal = signal;
                term.glide = false;
                for (unsigned g = 0; g < 4; ++g) {
                    term.from[g] = vld1q_f32(tap.encode + 4 * g);
                    term.step[g] = vsubq_f32(vld1q_f32(encodeTo + 4 * g), term.from[g]);
                }
                for (unsigned c = 0; c < channels; ++c) term.glide = term.glide || encodeTo[c] != tap.encode[c];
            }
            tap.delay = delay;
            std::copy_n(gain, bands, tap.gain);
            std::copy_n(encodeTo, 16, tap.encode);
            if (!used) tap.active = false;
        }
        if (channels == 4) encode<4>(terms, termCount, B, mix);
        else if (channels == 9) encode<9>(terms, termCount, B, mix);
        else encode<16>(terms, termCount, B, mix);
        write = (write + B) & (frames - 1);
        return faults;
    }
};

}  // namespace mspatial::core
