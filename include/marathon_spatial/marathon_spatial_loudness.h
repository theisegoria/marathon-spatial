/*
 * Marathon Spatial equal-loudness compensation, C API.
 *
 * The ear loses bass, and some extreme treble, faster than the middle as a sound gets quieter (the equal-loudness contours
 * of ISO 226:2023). A mix balanced at a reference level therefore sounds thin when it is played quietly on headphones or a
 * laptop. This restores the balance as the volume goes down: its target is the difference between the contour at the
 * listening level and the contour at the reference level, set to 0 dB at 1 kHz, scaled by an amount and clamped to a
 * maximum boost (or cut, when the listening level is above the reference).
 *
 * The target is realised with five fixed biquads (low shelves at 40, 150 and 500 Hz, a peak at 3 kHz, a high shelf at
 * 11 kHz) whose gains are fitted to it on the control thread. Volume changes glide (about 50 ms) without zipper noise.
 * When the object is disabled, or the listening level equals the reference, the output is the input bit for bit.
 *
 * Boosts raise peaks: up to max_boost_db in the bass. Run it before the output limiter. One thread calls process; one
 * other may change parameters; neither waits. Nothing here opens a device, and process neither locks nor allocates.
 */
#ifndef MARATHON_SPATIAL_LOUDNESS_H
#define MARATHON_SPATIAL_LOUDNESS_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MS_LOUDNESS_COMP_MAX_CHANNELS 32u

typedef struct ms_loudness_comp ms_loudness_comp;

typedef struct ms_loudness_comp_desc {
    float sample_rate;   /* 8 kHz to 384 kHz. */
    uint32_t channels;   /* 1 to MS_LOUDNESS_COMP_MAX_CHANNELS; every channel gets the same filter. */
} ms_loudness_comp_desc;

typedef struct ms_loudness_comp_params {
    int32_t enabled;        /* 0 passes the input through untouched (after a short glide back to flat). */
    float reference_phon;   /* Level the mix was balanced at. Default 83 (a mixing room's level). */
    float listening_phon;   /* Level it is heard at now. Both levels are clamped to the standard's 20 to 90 phon. */
    float amount;           /* Share of the full correction, 0 to 1. Default 1. */
    float max_boost_db;     /* Largest boost or cut anywhere, 0 to 24 dB. Default 12. */
} ms_loudness_comp_params;

/* enabled, reference 83 phon, listening 83 phon (so no change until the volume moves), amount 1, max boost 12 dB. */
void ms_loudness_comp_params_default(ms_loudness_comp_params* params);
/* The listening level for a playback volume in dB against the level the mix was made at (0 dB = reference, -20 dB = 20 dB
   quieter): reference_phon + volume_db, clamped to 20 to 90 phon. Set listening_phon from it when only the volume is known. */
float ms_loudness_comp_phon_for_volume(float reference_phon, float volume_db);

/* ISO 226:2023: the sound pressure level in dB SPL of a pure tone at hz heard at loudness level phon. Exact at the standard's
   29 one-third-octave frequencies from 20 Hz to 12.5 kHz; between them the level is interpolated in log frequency, and held
   beyond them. phon is clamped to 20 to 90. */
float ms_iso226_spl(float phon, float hz);

/* The target correction in dB at hz for params (0 at 1 kHz, 0 everywhere when disabled or at the reference level). Pure. */
float ms_loudness_comp_response(const ms_loudness_comp_params* params, float hz);
/* The response in dB of the filter bank fitted to params at sample_rate, at count frequencies: what process will do once
   the glide has settled. For UIs and tests. Pure, but it fits the bank, so call it once per curve, not once per point. */
ms_status ms_loudness_comp_filter_response(const ms_loudness_comp_params* params, float sample_rate, const float* hz, float* db,
                                           uint32_t count);

/* Starts with ms_loudness_comp_params_default: a bit-exact passthrough. */
ms_status ms_loudness_comp_create(const ms_loudness_comp_desc* desc, ms_loudness_comp** comp);
void ms_loudness_comp_destroy(ms_loudness_comp* comp);
/* Control thread: fits the bank (a few microseconds of work) and hands it to the render thread. Takes effect at the next
   process call, gliding there. */
ms_status ms_loudness_comp_set_params(ms_loudness_comp* comp, const ms_loudness_comp_params* params);
/* Render thread, in place: io[c] is channel c's samples, for the channel count given at creation. */
ms_status ms_loudness_comp_process(ms_loudness_comp* comp, float* const* io, uint32_t frames);
/* Render thread: clears the filter state and jumps to the current target without a glide. */
void ms_loudness_comp_reset(ms_loudness_comp* comp);

#ifdef __cplusplus
}
#endif

#endif
