// SPDX-License-Identifier: Apache-2.0
// Crosstalk cancellation: binaural sound on two loudspeakers.
//
// A binaural signal is meant for the ears, and headphones deliver it there. Loudspeakers do not: each ear also hears the far speaker, a
// little later and duller round the head, and that crosstalk collapses the image to the line between the speakers. A canceller feeds each
// speaker filtered copies of both channels so that, at the ears, the crosstalk cancels (Atal and Schroeder, 1960s; Cooper and Bauck's
// transaural stereo).
//
// The plant is a spherical head between two speakers: Brown and Duda's head-shadow filter for each speaker and ear, Woodworth's delay round
// the head, and the distance from each speaker. The head may sit off centre and turn, as a head tracker reports; the plant is then no
// longer symmetric, so the canceller is a full two-by-two inverse. It is normalised by the near ear's response at the centre, so it removes
// crosstalk and leaves the speakers' own sound alone.
//
// The design follows published least-squares methods:
//  - Tikhonov regularisation (Kirkeby and Nelson's fast deconvolution, 1998) caps the boost where the inverse would blow up, with one
//    constant weight at every frequency (never shaped over frequency: a regulariser constant in a band and growing outside it is claimed
//    in US 11778383).
//  - The inverse is fitted over several head positions around the given one at once, a least-squares sum over their plants: a cross in
//    the horizontal plane, the head turned either way and raised and lowered. That gives a much wider sweet spot.
//  - Only crosstalk inside a band, by default 200 Hz to 7 kHz, is cancelled: the plant is blended towards plain stereo outside it, so the
//    canceller is plain stereo there by construction.
//  - Optionally a desk under the speakers, as a mirror-image speaker below each one, is part of the plant.
//  - A gentle correction, at most 6 dB and smoothed over a third of an octave, flattens what the canceller leaves on the near ear.
// The filters add 5.3 ms.
//
// With an HRTF set the plant is measured instead: each speaker's direction from the head, in the head's own frame, reads both ears'
// responses from the set (the four nearest measurements, minimum-phase filters blended in frequency and their onset delays blended
// apart, so nothing comb-filters), with the distance law and the delay from each speaker added. A canceller designed on the
// listener's own set cancels deeper at the top of the band, where a sphere has no pinna.
#pragma once
#include <complex>
#include <cstdint>
#include <memory>
#include <vector>

#include "Common.hpp"

namespace mspatial::hrtf { class HrtfSet; }
namespace mspatial::core {

inline constexpr std::uint32_t kMaxCrosstalkTaps = 4096;

// Each speaker's own path, from a calibration (marathon_spatial_speaker_cal.h): a magnitude on the calibration's log grid,
// 20 x 2^(i / 12) Hz, held to 6 dB, and a delay. The plant's paths from each speaker are multiplied by it; the regulariser is unchanged.
inline constexpr std::uint32_t kSpeakerPlantGrid = 121;
struct SpeakerPlant {
    bool on = false;
    float delaySeconds[2]{};
    float magnitudeDb[2][kSpeakerPlantGrid]{};
};
// The plant's factor for one speaker at a frequency.
std::complex<double> speakerPlantFactor(const SpeakerPlant& plant, int speaker, double hz);

struct CrosstalkFilter {
    std::uint32_t taps = 0, partitions = 0, blockFrames = 0;
    std::uint32_t latencyFrames = 0;   // The modelling delay that keeps the inverse causal.
    std::uint64_t measuredHostTime = 0;  // When the head position it is designed for was measured (mach ticks); 0 untimed.
    std::uint32_t fadeBlocks = 1;        // Render blocks the engine crosses over to this filter in.
    std::vector<float> impulse[2][2];  // [speaker][channel]: what each input channel feeds into each speaker.
    Aligned<float> re, im;             // [speaker][channel][partition][blockFrames], packed as the engine's block FFT gives them.
};

// The plant at a frequency for the head where the parameters put it: [ear][speaker], relative to the near ear at the centre.
void crosstalkPlant(const ms_crosstalk_params& params, double hz, double speedOfSound, std::complex<double> out[2][2]);

// Designs the canceller for a rate and the engine's block size, on a measured plant from set when one is given at that rate, else on the
// spherical head. nullptr for parameters out of range.
std::unique_ptr<CrosstalkFilter> designCrosstalk(const ms_crosstalk_params& params, float rate, std::uint32_t blockFrames, double speedOfSound,
                                                 const hrtf::HrtfSet* set = nullptr, const SpeakerPlant* speakers = nullptr);
// Experimental off-thread design for measured latency/separation studies. Zero preserves the legacy delay.
// Explicit delay must be in 1..taps/4. Does not alter regularization, volume, head pose or engine defaults.
std::unique_ptr<CrosstalkFilter> designCrosstalkWithDelay(const ms_crosstalk_params& params, float rate,
    std::uint32_t blockFrames, double speedOfSound, std::uint32_t modelingDelayFrames,
    const hrtf::HrtfSet* set = nullptr, const SpeakerPlant* speakers = nullptr);
// The measured plant at a frequency, normalised as crosstalkPlant is, for tests.
void crosstalkPlantMeasured(const ms_crosstalk_params& params, const hrtf::HrtfSet& set, double hz, double speedOfSound, std::complex<double> out[2][2]);

// Robustness evaluation: what a canceller (or plain stereo, for nullptr) delivers to the ears of a head where `heard` puts it, through the
// spherical plant or a measured set's, in the terms CTC papers use. Separation is the near ear over the far ear for each input channel,
// averaged over the two channels, per third octave from 200 Hz to 6.3 kHz (ISO centres; the band 178 Hz to 7.1 kHz). ITD and IACC compare
// the ear signals with the binaural signal they should be, for six spherical-head sources at 30, 60 and 90 degrees either side: the ITD
// from the peak of the cross-correlation below 1.5 kHz, the IACC as its largest normalised value within 1 ms, 200 Hz to 7 kHz.
inline constexpr int kCrosstalkBands = 16;
struct CrosstalkEvaluation {
    double bandHz[kCrosstalkBands]{};
    double separationDb[kCrosstalkBands]{};
    double meanDb = 0.0, worstBandDb = 0.0;  // The mean over the bands in dB, and the worst band.
    double itdErrorUs = 0.0, iaccError = 0.0;  // Mean absolute error over the six sources.
};
CrosstalkEvaluation evaluateCrosstalk(const CrosstalkFilter* filter, const ms_crosstalk_params& heard, float rate, double speedOfSound,
                                      const hrtf::HrtfSet* set = nullptr);

// The same over a grid of head offsets around where `heard` puts the head: x across and z back, each in steps of the given count over
// +-max, yaw likewise, and height. The defaults are the 17 Nov 2026 robustness grid: 5 x 5 x 5 x 3 = 375 heads.
struct CrosstalkGridSpec {
    double xMax = 0.10, zMax = 0.10, yawMaxDegrees = 10.0, heightMax = 0.05;
    int xSteps = 5, zSteps = 5, yawSteps = 5, heightSteps = 3;
};
struct CrosstalkGridSummary {
    int points = 0;
    double centreMeanDb = 0.0;                    // At the grid's centre.
    double medianMeanDb = 0.0, worstMeanDb = 0.0;  // Of each head's mean separation.
    double worstBandDb = 0.0;                     // The worst band at any head.
    double bandMedianDb[kCrosstalkBands]{}, bandWorstDb[kCrosstalkBands]{};
    double medianItdErrorUs = 0.0, worstItdErrorUs = 0.0, medianIaccError = 0.0, worstIaccError = 0.0;
};
CrosstalkGridSummary evaluateCrosstalkGrid(const CrosstalkFilter* filter, const ms_crosstalk_params& heard, float rate, double speedOfSound,
                                           const hrtf::HrtfSet* set = nullptr, const CrosstalkGridSpec& spec = {});

}  // namespace mspatial::core
