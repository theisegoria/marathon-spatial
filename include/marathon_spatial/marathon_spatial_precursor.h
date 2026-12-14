/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Marathon Spatial failure precursors, C API.
 *
 * Things that are about to break say so first. A loaded timber joint creaks, a bolt slipping into bearing pings, a steel
 * member under load groans at its own frequency, concrete crackles with micro-cracks long before it lets go, and a rope
 * creaks and loses fibres one by one. This module turns how hard an element is working into those sounds and into a
 * vibration for the hands, from one state and one sample clock, so a listener can hear and feel which element is going
 * and how soon.
 *
 * The physics it follows (acoustic emission under load):
 *   - Emission starts at an onset share of capacity that depends on the material (concrete micro-cracking from about
 *     40 % of its strength, timber from about half, a steel member only near yield, glass barely before it goes).
 *   - It is driven by rising load (the Kaiser effect: a material reloaded below its earlier peak stays nearly silent), so
 *     the rate of change of utilisation counts as much as its level. Near failure it continues at a constant load
 *     (creep), and its rate grows as 1 / (1 - utilisation), the time-to-failure law of emission counts.
 *   - Damage lowers the onset (the Felicity effect): a cracked or yielded element talks at a lower load than a sound one.
 *   - Slip at a connection or a clamp (stick-slip) creaks or pings in proportion to its speed.
 *   - Yielding and cracking as they happen (growth of the yielded share) give pings and crackle.
 *   - Crackle magnitudes follow a power law whose exponent falls as failure nears (the b-value drop), so the big cracks
 *     come more often at the end.
 *   - A member's groan sits at its own modal frequency, which falls as sqrt(1 - P / Pcr) under compression and rises as
 *     sqrt(T) under tension, so the pitch itself tells the load.
 * Each event is drawn from a time-varying Poisson process (time rescaling: a unit exponential threshold against the
 * integrated rate), seeded, so the same states at the same frames give the same events and the same samples.
 *
 * What one instance gives per process call:
 *   - an event list (frame inside the call, voice, intensity, frequency, duration): the host can play recorded sounds
 *     for any voice from it, and then clears that voice's bit in audio_synth_mask;
 *   - optionally a mono audio signal synthesised for the voices left in the mask;
 *   - optionally a mono haptic signal for actuators held in the hands (energy between about 20 and 300 Hz): the creak's
 *     stick-slip pulse train itself, a tick per ping, the groan folded into the tactile band, taps for the crackle. It is
 *     made from the same events at the same frames as the sound.
 *
 * Threads: one thread at a time per instance; set_state, fail and process do not lock or allocate.
 */
#ifndef MARATHON_SPATIAL_PRECURSOR_H
#define MARATHON_SPATIAL_PRECURSOR_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_precursor ms_precursor;

typedef enum ms_precursor_material {
    MS_PRECURSOR_TIMBER = 0,
    MS_PRECURSOR_STEEL = 1,       /* a steel member or plate, and its bolted connections */
    MS_PRECURSOR_ALUMINIUM = 2,
    MS_PRECURSOR_CONCRETE = 3,
    MS_PRECURSOR_MASONRY = 4,
    MS_PRECURSOR_STEEL_CABLE = 5, /* stranded wire rope */
    MS_PRECURSOR_FIBRE_ROPE = 6,
    MS_PRECURSOR_CHAIN = 7,
    MS_PRECURSOR_GLASS = 8,
    MS_PRECURSOR_MATERIAL_COUNT = 9
} ms_precursor_material;

typedef enum ms_precursor_voice {
    MS_PRECURSOR_CREAK = 0,      /* stick-slip: a pulse train through the body's resonance */
    MS_PRECURSOR_PING = 1,       /* metal yielding, a bolt or a wire slipping or breaking: a short ring */
    MS_PRECURSOR_GROAN = 2,      /* the loaded member's own low mode, gliding with the load */
    MS_PRECURSOR_CRACKLE = 3,    /* brittle micro-cracking: clusters of tiny clicks */
    MS_PRECURSOR_FIBRE_SNAP = 4, /* a fibre or yarn parting: a sharp crack with a short zing */
    MS_PRECURSOR_FAILURE = 5,    /* the element let go (ms_precursor_fail); nothing follows it */
    MS_PRECURSOR_VOICE_COUNT = 6
} ms_precursor_voice;
#define MS_PRECURSOR_WARNING_VOICES 5u /* the voices before FAILURE */

typedef enum ms_precursor_behaviour {
    MS_PRECURSOR_BEND = 0,
    MS_PRECURSOR_BUCKLE = 1,
    MS_PRECURSOR_CRACK = 2,
    MS_PRECURSOR_SHATTER = 3,
    MS_PRECURSOR_SPLINTER = 4,
    MS_PRECURSOR_TEAR = 5,
    MS_PRECURSOR_SNAP = 6,
    MS_PRECURSOR_CRUMPLE = 7,
    MS_PRECURSOR_BEHAVIOUR_COUNT = 8
} ms_precursor_behaviour;

/* How one voice answers the load. weight 0 turns the voice off for this material. */
typedef struct ms_precursor_voice_rule {
    float weight;          /* scales its rate and level, 0 to 4 */
    float onset;           /* utilisation (load / capacity) where it begins, 0 to 0.99 */
    float max_rate_hz;     /* events per second at full drive (utilisation 1, load rising at the reference rate) */
    float slip_share;      /* events per second per unit of normalised slip speed, as a share of max_rate_hz */
    float yield_share;     /* events per second per unit of normalised yield growth, as a share of max_rate_hz */
    float duration_s;      /* typical length of one event */
} ms_precursor_voice_rule;

/* Plain data. Start from ms_precursor_params_default and change any field. */
typedef struct ms_precursor_params {
    ms_precursor_material material;
    ms_precursor_voice_rule voice[MS_PRECURSOR_WARNING_VOICES];
    float hold_share;            /* share of the drive that continues at a constant load (creep), 0 to 1 */
    float felicity;              /* how far full damage lowers every onset, as a share of it, 0 to 1 */
    float rate_reference_per_s;  /* utilisation rise per second that counts as fast */
    float slip_reference_m_s;    /* slip speed that counts as one unit */
    float slip_threshold_m_s;    /* slower slip is silent (creep the ear cannot hear) */
    float yield_reference_per_s; /* growth of the yielded share per second that counts as one unit */
    float member_frequency_hz;   /* groan: the member's first mode, unloaded (compression) or at rated load (tension) */
    float body_frequency_hz;     /* creak and ping: the main resonance of the part that sounds */
    float rate_smoothing_ms;     /* the utilisation rate is smoothed over this */
    float audio_gain;
    float haptic_gain;
    uint32_t audio_synth_mask;   /* bit (1 << voice): synthesise that voice's sound; haptics are always made */
    uint32_t seed;               /* nonzero */
} ms_precursor_params;

/* What the solver says about the element now. */
typedef struct ms_precursor_state {
    float utilisation;       /* load over capacity: 1 is the rated limit; above 1 the element is failing progressively */
    float yielded_fraction;  /* 0 to 1: yielded, cracked or torn share (ductile damage, crack opening, connection tear) */
    float slip_speed_m_s;    /* sliding speed at a connection, a clamp or a brake; 0 when stuck */
    int32_t compression;     /* nonzero: carried in compression (the groan falls with load); else tension or bending */
} ms_precursor_state;

/* The drive the rates are computed from: the state plus the rates of change the instance derives on its own clock. */
typedef struct ms_precursor_drive {
    float utilisation, utilisation_rate_per_s;
    float yielded_fraction, yield_rate_per_s;
    float slip_speed_m_s;
    int32_t compression;
} ms_precursor_drive;

typedef struct ms_precursor_expectation {
    float rate_hz[MS_PRECURSOR_WARNING_VOICES];    /* expected events per second */
    float intensity[MS_PRECURSOR_WARNING_VOICES];  /* 0 to 1: level of an average event */
    float groan_hz;                                 /* the member's frequency at this load */
    float urgency;                                  /* 0 to 1: one number for how close the element is to going */
} ms_precursor_expectation;

typedef struct ms_precursor_event {
    uint32_t frame;       /* sample inside this process call */
    uint8_t voice;        /* ms_precursor_voice */
    uint8_t behaviour;    /* FAILURE only: ms_precursor_behaviour */
    uint16_t reserved;
    float intensity;      /* 0 to 1 */
    float frequency_hz;   /* main frequency (groan: the member's; creak: the stick-slip pulse rate; else the ring) */
    float duration_s;
} ms_precursor_event;

typedef struct ms_precursor_status {
    ms_precursor_drive drive;               /* as of the last process call */
    ms_precursor_expectation expectation;
    uint64_t frames;                        /* rendered since creation or reset */
    uint32_t events[MS_PRECURSOR_VOICE_COUNT];
    uint32_t events_dropped;                /* did not fit the caller's event array */
    uint32_t voices_stolen;                 /* the synthesis pool was full */
    int32_t failed;
} ms_precursor_status;

/* Defaults per material: the onsets, rates and resonances described above. Every value is a starting point for a
   listening and feel pass, not a measurement of a particular part. */
ms_status ms_precursor_params_default(ms_precursor_material material, ms_precursor_params* params);
/* What a solver's failure of this material is: BUCKLE for a steel or aluminium member in compression, BEND otherwise,
   SPLINTER for timber, CRUMPLE for concrete or masonry crushed in compression, CRACK otherwise, SNAP for lines,
   SHATTER for glass. */
ms_precursor_behaviour ms_precursor_default_behaviour(ms_precursor_material material, int32_t compression);
const char* ms_precursor_material_name(ms_precursor_material material);
const char* ms_precursor_voice_name(ms_precursor_voice voice);
const char* ms_precursor_behaviour_name(ms_precursor_behaviour behaviour);

/* The rates and levels a drive produces. Pure; the instance uses the same function. Every rate and intensity is
   nondecreasing in utilisation, its rise, the yielded share, its growth and the slip speed, and all are zero while
   utilisation is under every onset, nothing yields and nothing slips. */
ms_status ms_precursor_expect(const ms_precursor_params* params, const ms_precursor_drive* drive, ms_precursor_expectation* out);

/* params may be null for the steel default. sample_rate 8 kHz to 192 kHz. */
ms_status ms_precursor_create(float sample_rate, const ms_precursor_params* params, ms_precursor** precursor);
void ms_precursor_destroy(ms_precursor* precursor);
/* Takes effect at the next process call; the voices sounding keep going. A new material keeps the clock and the state. */
ms_status ms_precursor_set_params(ms_precursor* precursor, const ms_precursor_params* params);
/* The element now. Rates are derived from the change since the previous call over the frames rendered between them. */
ms_status ms_precursor_set_state(ms_precursor* precursor, const ms_precursor_state* state);
/* The element failed. The next process call emits one FAILURE event at its first frame, with this intensity (0 to 1),
   and no precursor follows until reset. */
ms_status ms_precursor_fail(ms_precursor* precursor, ms_precursor_behaviour behaviour, float intensity);
/* Renders frames. audio and haptic are frames samples each and may be null. events may be null (capacity 0); count
   receives the events written. Adds nothing to the outputs: it writes them. */
ms_status ms_precursor_process(ms_precursor* precursor, uint32_t frames, float* audio, float* haptic, ms_precursor_event* events,
                               uint32_t capacity, uint32_t* count);
/* Clears the clock, the state, every voice and the failed flag, and reseeds. */
void ms_precursor_reset(ms_precursor* precursor);
void ms_precursor_get_status(const ms_precursor* precursor, ms_precursor_status* status);

#ifdef __cplusplus
}
#endif

#endif
