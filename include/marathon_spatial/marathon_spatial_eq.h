/*
 * Marathon Spatial headphone equalisation, C API.
 *
 * HRTF sets assume a flat playback chain; real headphones are not flat, and their peaks and dips smear the pinna cues that place
 * sounds above and behind. A parametric correction for the listener's own model fixes that. The library ships no measurement data:
 * the listener brings an Equalizer APO or AutoEq "ParametricEQ.txt" file (its "Preamp:" line and "Filter N: ON PK|LSC|HSC|LP|HP
 * Fc … Hz Gain … dB Q …" lines), or fills the struct directly.
 */
#ifndef MARATHON_SPATIAL_EQ_H
#define MARATHON_SPATIAL_EQ_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MS_MAX_OUTPUT_EQ 16u

typedef enum ms_eq_type {
    MS_EQ_PEAK = 0,
    MS_EQ_LOW_SHELF = 1,
    MS_EQ_HIGH_SHELF = 2,
    MS_EQ_LOW_PASS = 3,
    MS_EQ_HIGH_PASS = 4
} ms_eq_type;

typedef struct ms_eq_filter {
    ms_eq_type type;
    float hz, gain_db, q;
} ms_eq_filter;

typedef struct ms_output_eq {
    float preamp_db;
    uint32_t count;
    ms_eq_filter filters[MS_MAX_OUTPUT_EQ];
} ms_output_eq;

/* Parses an Equalizer APO / AutoEq parametric file. Filters marked OFF and lines it does not know are skipped; shelves without a
   Q take 0.707. MS_ERR_BAD_FILE when no filter and no preamp were found, MS_ERR_LIMIT_REACHED past MS_MAX_OUTPUT_EQ filters (the
   first ones are kept). */
ms_status ms_output_eq_parse(const char* text, ms_output_eq* eq);

/* The correction on an engine's finished stereo pair, after the crosstalk canceller and virtual bass, before bass management and
   the limiter. NULL turns it off, as an engine starts. MS_ERR_INVALID_ARGUMENT for a filter out of range (20 Hz to 0.45 x rate,
   gain within 24 dB, Q 0.1 to 20, preamp within 24 dB). Any thread; takes effect at the next block; filter states carry over. */
ms_status ms_engine_set_output_eq(ms_engine* engine, const ms_output_eq* eq);

#ifdef __cplusplus
}
#endif

#endif
