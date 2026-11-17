/*
 * Marathon Spatial virtual bass, C API.
 *
 * Small speakers (a laptop's, a controller's) cannot move enough air below a few hundred hertz. The ear, though, hears a
 * low note when it is given only that note's harmonics: the missing fundamental. This takes the band a speaker cannot
 * play, makes its second, third and fourth harmonics at the same level, and adds them where the speaker can play.
 *
 * The harmonics are made from the low band divided by its own level, so their balance does not change with loudness.
 * No look-ahead and no delay on the original signal. One thread calls process; one other may change parameters; neither
 * waits. Nothing here opens a device, and process neither locks nor allocates.
 */
#ifndef MARATHON_SPATIAL_BASS_H
#define MARATHON_SPATIAL_BASS_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_virtual_bass ms_virtual_bass;

typedef struct ms_virtual_bass_params {
    float cutoff_hz;      /* Below this the speaker is taken to be silent. */
    float amount;         /* Gain on the harmonics. 0 is off. */
    float harmonic[3];    /* Levels of the 2nd, 3rd and 4th harmonic against the fundamental's own level. */
    float keep_low;       /* Share of the original low band left in the output, 0 to 1. 0 saves the speaker's excursion. */
} ms_virtual_bass_params;

typedef enum ms_virtual_bass_preset {
    MS_VIRTUAL_BASS_LAPTOP = 0,      /* Built-in laptop speakers: cut-off 160 Hz. */
    MS_VIRTUAL_BASS_DESKTOP = 1,     /* Small desktop pair: cut-off 90 Hz, lighter. */
    MS_VIRTUAL_BASS_CONTROLLER = 2,  /* A controller's speaker: cut-off 450 Hz, and the low band removed. */
    MS_VIRTUAL_BASS_PRESET_COUNT = 3
} ms_virtual_bass_preset;

void ms_virtual_bass_params_default(ms_virtual_bass_params* params);
ms_status ms_virtual_bass_params_preset(ms_virtual_bass_preset preset, ms_virtual_bass_params* params);

/* params may be null for the default (laptop). */
ms_status ms_virtual_bass_create(float sample_rate, const ms_virtual_bass_params* params, ms_virtual_bass** bass);
void ms_virtual_bass_destroy(ms_virtual_bass* bass);
/* Control thread. Takes effect at the next process call. */
ms_status ms_virtual_bass_set_params(ms_virtual_bass* bass, const ms_virtual_bass_params* params);
/* Render thread, in place. right may be null for mono. The harmonics come from the two channels' sum and go to both. */
ms_status ms_virtual_bass_process(ms_virtual_bass* bass, float* left, float* right, uint32_t frames);
void ms_virtual_bass_reset(ms_virtual_bass* bass);

/* Virtual bass on an engine's finished stereo pair, after the crosstalk canceller and before bass management and the limiter:
   for laptop and small desktop speakers. NULL turns it off, which is how an engine starts. It does nothing on an engine with more
   than two output channels. Any thread; takes effect at the next block. */
ms_status ms_engine_set_virtual_bass(ms_engine* engine, const ms_virtual_bass_params* params);

#ifdef __cplusplus
}
#endif

#endif
