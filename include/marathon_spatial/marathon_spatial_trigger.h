/*
 * Marathon Spatial trigger-break prediction, C API.
 *
 * A game learns that a trigger pull broke (the shot) from the finger: the input report that first shows the trigger past its
 * break. Whatever answers that in the hands, the grips' kick and the adaptive trigger letting go of its wall, then reaches the
 * hands a whole haptic route later (about 40 ms on Bluetooth), well after the shot is heard. A pull, though, is a fast,
 * smooth motion: from the last few input reports (a DualSense reports at about 250 Hz over Bluetooth) the travel and its rate
 * say when the break will come. This predictor watches the reports and says, once per pull, "the break is t seconds away" as
 * soon as t falls inside the lead the host can use, then confirms the break when it comes or calls the prediction off when the
 * finger stops, slows or goes back first. A host issues the response ahead on PREDICT and stops it on CANCEL if it has not yet
 * left for the pad; one that had is a phantom (felt for a shot that was never fired), which the host counts.
 *
 * The fit: a least-squares quadratic (travel against time) over the last `window` reports, which follows a pull that is still
 * speeding up or already slowing down. The break is the first time the fitted curve reaches break_position; a curve that turns
 * back before it reaches it predicts nothing, and so does one that would cross the break slowly or stop within `margin` past it
 * (a finger braking to a halt near the break, which is most of the phantoms otherwise).
 *
 * Pure computation on numbers the host passes in: no device, no clock of its own, no allocation after create. One thread.
 */
#ifndef MARATHON_SPATIAL_TRIGGER_H
#define MARATHON_SPATIAL_TRIGGER_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_trigger_break ms_trigger_break;

typedef struct ms_trigger_break_params {
    float break_position;    /* Travel, 0 to 1, at which the game fires (its press threshold or the weapon's break). 0.6. */
    float arm_position;      /* No prediction below this travel (take-up: a finger resting on the trigger). 0.08. */
    float min_velocity;      /* Travel per second below which no break is predicted (a slow squeeze waits for the break). 3. */
    float stop_velocity;     /* A placed prediction is called off when the rate falls below this. 1. */
    float horizon_seconds;   /* Never predict further ahead than this, whatever lead the host asks for. 0.06. */
    float tolerance_seconds; /* A break this late after its predicted moment still confirms it; later calls it off. 0.024. */
    float rearm_position;    /* After a break, the trigger must come back below this before the next pull is watched. 0.4. */
    uint32_t window;         /* Reports in the fit, 3 to 16. 5 (20 ms at 250 Hz). */
    /* Added after the first family test (38 % phantoms without them): a pull is predicted only when its fitted curve goes on past
       the break by this much travel, still moving at min_velocity or more when it crosses the break. A finger that is braking to a
       stop just short of the break fails both. 0.1. */
    float margin;
} ms_trigger_break_params;

typedef enum ms_trigger_event {
    MS_TRIGGER_NONE = 0,     /* nothing new */
    MS_TRIGGER_PREDICT = 1,  /* a break is predicted: seconds_to_break holds how far ahead (issue the response now) */
    MS_TRIGGER_CANCEL = 2,   /* the predicted break will not come (finger stopped, slowed or went back, or it is overdue) */
    MS_TRIGGER_CONFIRM = 3,  /* the predicted break came: seconds_to_break holds how late it was against the prediction */
    MS_TRIGGER_BREAK = 4     /* a break came that was not predicted (the host responds as it always did) */
} ms_trigger_event;

typedef struct ms_trigger_break_stats {
    uint64_t predicted, confirmed, cancelled, unpredicted;
    double mean_error_seconds;   /* mean of (actual - predicted) break time over confirmed predictions */
    double worst_error_seconds;  /* largest |actual - predicted| */
} ms_trigger_break_stats;

void ms_trigger_break_params_default(ms_trigger_break_params* params);
/* params may be null for the default. */
ms_status ms_trigger_break_create(const ms_trigger_break_params* params, ms_trigger_break** predictor);
void ms_trigger_break_destroy(ms_trigger_break* predictor);
ms_status ms_trigger_break_set_params(ms_trigger_break* predictor, const ms_trigger_break_params* params);
void ms_trigger_break_reset(ms_trigger_break* predictor);
/* One input report: its time (seconds, any monotonic origin, increasing) and the trigger's travel (0 to 1). lead_seconds: how
   far ahead the host wants to act (what its response channel is slower than the shot's sound); 0 or less predicts nothing but
   still reports breaks. seconds_to_break may be null. */
ms_trigger_event ms_trigger_break_push(ms_trigger_break* predictor, double time_seconds, float travel, double lead_seconds,
                                       double* seconds_to_break);
/* Whether a prediction is placed and waiting for its break. */
int ms_trigger_break_pending(const ms_trigger_break* predictor);
ms_trigger_break_stats ms_trigger_break_get_stats(const ms_trigger_break* predictor);

#ifdef __cplusplus
}
#endif

#endif
