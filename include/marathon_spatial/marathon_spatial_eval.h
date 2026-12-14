/* SPDX-License-Identifier: Apache-2.0
 *
 * Marathon Spatial objective evaluation, C API.
 *
 * Numbers for what a listener would otherwise have to judge, measured offline from rendered samples or impulse responses:
 * interaural coherence and IACC, band levels, room decay (EDT, T20, T30, C50, C80, D50), colouration, a crosstalk canceller's channel
 * separation, a sagittal-plane localisation model and externalisation cues. Each is re-implemented here from the published method
 * named beside it; no code from the Auditory Modeling Toolbox or any other GPL or EUPL source is used. None of it opens a device or
 * runs on the render side: every call may allocate and take time. Measurements prove the cues; only listening proves the sound.
 */
#ifndef MARATHON_SPATIAL_EVAL_H
#define MARATHON_SPATIAL_EVAL_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Third-octave centres (IEC 61260 base-ten series, 1000 * 10^(k/10)) from low_hz to high_hz. Returns how many there are; writes at
   most capacity. */
uint32_t ms_eval_third_octaves(float low_hz, float high_hz, float* centres_hz, uint32_t capacity);

/* Interaural coherence per band: Re(S_LR) / sqrt(S_LL S_RR), with the cross and auto spectra summed over each band, centre *
   2^(+-bandwidth_octaves / 2), and averaged over Hann-windowed frames of 4096 samples at 50 % overlap (Welch), each frame weighted by
   the inverse of its own power in the band so a decaying tail's quiet frames count as much as its loud ones. The same quantity as
   ms_hrtf_diffuse_coherence, so a late field can be compared with the set's diffuse-field coherence band by band. Needs at least
   4096 frames; the estimate's spread falls with the number of frames and of bins in the band. */
ms_status ms_eval_coherence(const float* left, const float* right, uint32_t frames, float sample_rate, const float* centres_hz,
                            uint32_t bands, float bandwidth_octaves, float* coherence);

/* Power per band, dB (10 log10 of the band's summed Welch power; only differences between bands or signals are meaningful). */
ms_status ms_eval_band_levels(const float* signal, uint32_t frames, float sample_rate, const float* centres_hz, uint32_t bands,
                              float bandwidth_octaves, float* level_db);

/* Interaural cross-correlation coefficient (ISO 3382-1:2009, annex A): the largest magnitude of the normalised cross-correlation of
   left and right over lags within +-max_lag_seconds (0 takes 1 ms). lag_seconds may be NULL; positive when right lags left. */
ms_status ms_eval_iacc(const float* left, const float* right, uint32_t frames, float sample_rate, float max_lag_seconds, float* iacc,
                       float* lag_seconds);

/* Room decay of an impulse response (ISO 3382-1:2009 and ISO 3382-2:2008): Schroeder backward integration, then least-squares lines
   over 0 to -10 dB (EDT), -5 to -25 dB (T20) and -5 to -35 dB (T30), each extrapolated to 60 dB. Time zero is the first sample within
   20 dB of the peak. band_hz 0 measures the broadband response; otherwise an octave band around band_hz, filtered time reversed so the
   filter's own ringing does not lengthen the decay. A metric whose range the response does not reach (10 dB of margin below its
   bottom) is NaN. The response should be free of background noise, as a rendered one is: there is no noise compensation. */
typedef struct ms_eval_decay {
    float edt_seconds, t20_seconds, t30_seconds;
    float c50_db, c80_db, d50;  /* Clarity and definition: early (to 50 or 80 ms) over late energy. */
    float range_db;             /* Depth of the Schroeder curve that was usable. */
} ms_eval_decay;
ms_status ms_eval_decay_ir(const float* response, uint32_t frames, float sample_rate, float band_hz, ms_eval_decay* decay);

/* Colouration of a response's power spectrum between low_hz and high_hz: the standard deviation and the peak-to-peak of its
   third-octave levels about their mean, and the spectral flatness of its bins (geometric over arithmetic mean power; 1 is flat). */
typedef struct ms_eval_colouration_result {
    float deviation_db, peak_to_peak_db, flatness;
} ms_eval_colouration_result;
ms_status ms_eval_colouration(const float* response, uint32_t frames, float sample_rate, float low_hz, float high_hz,
                              ms_eval_colouration_result* colouration);

/* A crosstalk canceller's channel separation per band, dB: the power at the ear a signal is meant for over the power at the other
   ear, from the two ear signals of a one-sided test (third-octave bands at the centres given). */
ms_status ms_eval_separation(const float* ipsilateral, const float* contralateral, uint32_t frames, float sample_rate,
                             const float* centres_hz, uint32_t bands, float* separation_db);

/* Sagittal-plane localisation, after Baumgartner, Majdak and Laback (2014), "Modeling sound-source localization in sagittal planes
   for human listeners", J. Acoust. Soc. Am. 136(2): directional transfer functions (each set's common transfer function removed)
   through a fourth-order gammatone filterbank at one band per ERB from 0.7 to 18 kHz (Glasberg and Moore 1990), positive spectral
   gradients, comparison with the listener's own templates in the same sagittal plane, a sigmoid similarity of sensitivity
   `sensitivity` (0 takes 0.5) and slope 6 per dB, binaural weighting with a 13 degree constant, and 17 degrees of response scatter.
   rendered is what the listener hears; listener stands for their ears. Targets: rendered directions within 5 degrees of the lateral
   angle given, polar angles -30 to 210 degrees. Re-implemented from the paper's equations; its constants are from the paper and have
   not been checked against its reference data, so use the numbers to compare sets, not as absolute predictions. */
typedef struct ms_eval_localisation_result {
    float polar_error_degrees;   /* Local polar RMS error: responses within 90 degrees of the target. */
    float quadrant_error_rate;   /* Share of responses 90 degrees or more off, 0 to 1 (front-back and up-down confusions). */
    uint32_t targets;            /* Target directions used; 0 when the plane is empty. */
} ms_eval_localisation_result;
ms_status ms_eval_localisation(const ms_hrtf* rendered, const ms_hrtf* listener, float lateral_degrees, float sensitivity,
                               ms_eval_localisation_result* result);

/* Externalisation cues of a binaural response pair against a reference pair (the listener's own ears for the same direction, or a
   reverberant reference), after the cue set of Baumgartner and Majdak (2021), "Decision making in auditory externalization
   perception", Acta Acustica 5: the monaural spectral gradient deviation (MSG, dB, mean over both ears and ERB bands 0.7-18 kHz of
   |gradient - reference gradient|), the interaural spectral difference deviation (ISS, dB, standard deviation over bands of the
   interaural level difference against the reference's) and the interaural coherence deviation (IC, |IACC - reference IACC|).
   index combines them as 0.5 exp(-MSG / 2 dB) + 0.3 exp(-ISS / 3 dB) + 0.2 exp(-IC / 0.2), 1 for a pair identical to the reference.
   That mapping is ours and is not fitted to the paper's ratings: track the cues and the index as regressions, not as predicted
   ratings. */
typedef struct ms_eval_externalisation_result {
    float msg_db, iss_db, ic_deviation;
    float index;
} ms_eval_externalisation_result;
ms_status ms_eval_externalisation(const float* left, const float* right, const float* reference_left, const float* reference_right,
                                  uint32_t frames, float sample_rate, ms_eval_externalisation_result* result);

#ifdef __cplusplus
}
#endif

#endif
