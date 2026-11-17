/*
 * Marathon Spatial audio-to-haptics, C API.
 *
 * Turns any audio stream into a two-channel vibration stream for a pair of wide-band actuators held in the hands, such as
 * the voice coils in a DualSense's grips. The output is at the input's sample rate; the host resamples it to the device.
 *
 * What the hands get, from one mono fold of the input:
 *   body       the band below the crossover, passed through, because skin feels it directly;
 *   sustain    everything above the crossover as one sine inside the tactile band: three bands are measured, the sine's
 *              level is their combined level and its pitch their weighted mean, each band pulling toward its own
 *              carrier, so a brighter sound feels higher and a ring keeps its own decay;
 *   transient  each onset as a short burst, dull for a thump and crisp for a click, so hits stay sharp;
 * then a loudness curve (sensation grows more slowly than level), a gate, a balance between the hands that follows the
 * input's own left-right balance or a direction the host gives, an optional actuator equaliser and a soft ceiling.
 *
 * No look-ahead: the only delay is the filters' own, under a millisecond in the body band, and about 3 ms on the burst
 * of an onset. One thread calls process; one other thread may change parameters and the direction, and neither waits.
 * Nothing here opens a device, and process neither locks nor allocates.
 */
#ifndef MARATHON_SPATIAL_HAPTICS_H
#define MARATHON_SPATIAL_HAPTICS_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MS_AUDIO_HAPTICS_BANDS 3u

typedef struct ms_audio_haptics ms_audio_haptics;

/* Plain data. Start from the default or a preset and change any field. */
typedef struct ms_audio_haptics_params {
    float body_low_hz;          /* Below this nothing is felt and the actuator only heats. */
    float crossover_hz;         /* Body below, sustain bands above. */
    float band_split_hz[2];     /* Edges between the three sustain bands. */
    float body_gain;
    float band_gain[MS_AUDIO_HAPTICS_BANDS];
    float carrier_hz[MS_AUDIO_HAPTICS_BANDS];
    float envelope_attack_ms, envelope_release_ms;
    float transient_gain;       /* 0 turns onsets off. */
    float transient_threshold_db; /* How far the fast level must rise above the slow one. */
    float transient_dull_hz, transient_bright_hz;
    float transient_refractory_ms;
    float gate_db;              /* Input level, dB full scale, under which nothing is felt. */
    float loudness_exponent;    /* Felt level = level ^ exponent. 1 is linear; lower lifts quiet content. */
    float width;                /* Exaggerates the input's own left-right balance. 0 keeps both hands equal. */
    float far_hand_floor;       /* The quiet hand never goes below this share: one shell couples both. */
    float resonance_hz, resonance_db, resonance_q; /* Actuator equaliser, a peak filter. 0 dB is off. */
    float drive;                /* Gain into the ceiling. */
    float ceiling;              /* Soft limit on each output, 0 to 1. */
} ms_audio_haptics_params;

typedef enum ms_audio_haptics_preset {
    MS_AUDIO_HAPTICS_GENERAL = 0,
    MS_AUDIO_HAPTICS_WEAPON = 1,
    MS_AUDIO_HAPTICS_EXPLOSION = 2,
    MS_AUDIO_HAPTICS_IMPACT = 3,
    MS_AUDIO_HAPTICS_FOOTSTEP = 4,
    MS_AUDIO_HAPTICS_AMBIENCE = 5,
    MS_AUDIO_HAPTICS_MUSIC = 6,
    MS_AUDIO_HAPTICS_VOICE = 7,   /* Silent: speech should not shake the hands. */
    MS_AUDIO_HAPTICS_PRESET_COUNT = 8
} ms_audio_haptics_preset;

void ms_audio_haptics_params_default(ms_audio_haptics_params* params);
ms_status ms_audio_haptics_params_preset(ms_audio_haptics_preset preset, ms_audio_haptics_params* params);
const char* ms_audio_haptics_preset_name(ms_audio_haptics_preset preset);

/* params may be null for the default. */
ms_status ms_audio_haptics_create(float sample_rate, const ms_audio_haptics_params* params, ms_audio_haptics** haptics);
void ms_audio_haptics_destroy(ms_audio_haptics* haptics);

/* Control thread. Takes effect at the next process call; filter states carry over. */
ms_status ms_audio_haptics_set_params(ms_audio_haptics* haptics, const ms_audio_haptics_params* params);
/* Control thread. pan runs from -1, all left hand, to 1, all right hand. amount 0 leaves the input's own balance in
   charge, 1 gives the direction full charge. For a mono source placed in a scene, pass the sine of its azimuth and 1. */
void ms_audio_haptics_set_direction(ms_audio_haptics* haptics, float pan, float amount);

/* Render thread. input holds frames x channels interleaved samples, channels 1 or 2. left and right each take frames
   samples and may not overlap the input. */
ms_status ms_audio_haptics_process(ms_audio_haptics* haptics, const float* input, uint32_t channels, uint32_t frames, float* left,
                                   float* right);
/* Render thread, or any thread while process is not running. Clears every filter and voice. */
void ms_audio_haptics_reset(ms_audio_haptics* haptics);

/* Peaks over the last process call, for meters. Any thread. */
typedef struct ms_audio_haptics_meter {
    float body, band[MS_AUDIO_HAPTICS_BANDS], transient;
    float left, right;
    float pan;              /* The balance in use, -1 to 1. */
    uint32_t onsets;        /* Onsets since creation or reset. */
} ms_audio_haptics_meter;
void ms_audio_haptics_get_meter(const ms_audio_haptics* haptics, ms_audio_haptics_meter* meter);

#ifdef __cplusplus
}
#endif

#endif
