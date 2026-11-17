/*
 * Marathon Spatial latency measurement, C API.
 *
 * How late one output is: play a chirp through it, record it with a microphone, and find the delay between what was sent and what
 * came back, by phase-transform cross-correlation (GCC-PHAT), which keeps a sharp peak through a coloured speaker and a room.
 * Measure a controller's speaker and the main speakers the same way and the difference aligns them. Nothing here opens a device:
 * the host plays and records.
 */
#ifndef MARATHON_SPATIAL_LATENCY_H
#define MARATHON_SPATIAL_LATENCY_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A logarithmic sweep from low_hz to high_hz over frames samples at sample_rate, faded in and out over 5 ms, peak 0.5. */
ms_status ms_latency_chirp(float sample_rate, float low_hz, float high_hz, uint32_t frames, float* out);

/* Where reference starts in recording, in seconds, searching delays up to max_seconds. confidence is the correlation peak over the
   next highest away from it, 1 and up; under about 3, treat the result as unreliable. MS_ERR_NOT_FOUND when the recording is
   shorter than the reference or silent. */
ms_status ms_latency_estimate(const float* reference, uint32_t reference_frames, const float* recording, uint32_t recording_frames,
                              float sample_rate, float max_seconds, float* seconds, float* confidence);

#ifdef __cplusplus
}
#endif

#endif
