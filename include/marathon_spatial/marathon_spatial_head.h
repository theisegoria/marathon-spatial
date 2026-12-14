/* SPDX-License-Identifier: Apache-2.0
 *
 * Marathon Spatial head pose conditioning, C API.
 *
 * Between a head tracker (headphone motion sensors, a camera) and ms_head_set_orientation_at: a 1-euro filter on the orientation
 * (Casiez, Roussel and Vogel, "1 euro filter: a simple speed-based low-pass filter for noisy input in interactive systems", CHI 2012),
 * which steadies a still head and follows a moving one with little lag, and a re-centre that makes the present orientation straight
 * ahead. Re-centring happens only when the host calls ms_head_filter_recenter, on the listener's own action (a button, a menu
 * transition the listener chose). Nothing here re-centres or drifts back by itself: no hold-then-return, no re-centring when devices
 * are still, no yaw high-pass. Pure maths, no device, any thread (one filter per thread at a time).
 */
#ifndef MARATHON_SPATIAL_HEAD_H
#define MARATHON_SPATIAL_HEAD_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_head_filter ms_head_filter;
typedef struct ms_head_filter_params {
    float min_cutoff_hz;        /* Cut-off of a still head, 0.05 to 30. Default 1. */
    float beta;                 /* Hz of cut-off added per rad/s of turning, 0 to 100. Default 5. */
    float derivative_cutoff_hz; /* Smoothing of the turning speed itself, 0.1 to 30. Default 1. */
    uint32_t smoothing;         /* 0 passes each pose straight through (re-centring still applies). Default 1. */
} ms_head_filter_params;
void ms_head_filter_params_default(ms_head_filter_params* params);
/* params may be NULL for the defaults. MS_ERR_INVALID_ARGUMENT out of range. */
ms_status ms_head_filter_create(const ms_head_filter_params* params, ms_head_filter** filter);
void ms_head_filter_destroy(ms_head_filter* filter);
/* One sensor orientation at its host time in seconds (any monotonic clock). Returns the filtered orientation relative to the last
   re-centre, normalised. The first pose passes through. A time that does not advance repeats the last output. */
ms_quat ms_head_filter_push(ms_head_filter* filter, ms_quat orientation, double seconds);
/* The filtered orientation now becomes straight ahead for every later push. */
void ms_head_filter_recenter(ms_head_filter* filter);
/* Forgets the history (and the re-centre): the next pose passes through. */
void ms_head_filter_reset(ms_head_filter* filter);

#ifdef __cplusplus
}
#endif

#endif
