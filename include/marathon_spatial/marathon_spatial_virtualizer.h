/*
 * Marathon Spatial stereo virtualizer for headphones, C API.
 *
 * Plain stereo (music, interface sounds, cinematics, voice chat) on headphones sounds inside the head, because each ear hears
 * only its own channel. This plays the pair as two loudspeakers in front of the listener, at plus and minus angle_degrees: each
 * channel reaches both ears through the HRTF pair of its speaker's direction, so each ear also hears the other channel, later
 * and shadowed by the head, as it would from real speakers. A few early reflections (room_mix) put the speakers in a small room.
 * Below bass_mono_hz the two channels are summed to mono and bypass the HRTF, so the low end stays centred and solid.
 *
 * The HRTF filters are interpolated from any engine HRTF set (ms_hrtf_load, ms_hrtf_import_sofa, ms_hrtf_create_sphere); without
 * one it uses the analytic sphere head. Turned off it is a bit-identical passthrough; turning it on or off, and every parameter
 * change, crossfades. One thread calls process; one other may change parameters or the HRTF; neither waits on the other.
 * process neither locks nor allocates; set_params and set_hrtf allocate and must not be called from the render side.
 */
#ifndef MARATHON_SPATIAL_VIRTUALIZER_H
#define MARATHON_SPATIAL_VIRTUALIZER_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_virtualizer ms_virtualizer;

typedef struct ms_virtualizer_params {
    float angle_degrees;  /* Each virtual speaker's azimuth off centre, 10 to 45. 30 is the standard stereo triangle. */
    float room_mix;       /* Early reflections, 0 (anechoic) to 1. */
    float width;          /* Side (L - R) gain before the speakers, 0 (mono) to 2. 1 leaves the mix as it is. */
    float bass_mono_hz;   /* Crossover under which both ears get the mono sum, unfiltered: 40 to 500, or 0 for none. */
    int32_t enabled;      /* 0 is a bit-identical passthrough once the crossfade has finished. */
} ms_virtualizer_params;

typedef struct ms_virtualizer_desc {
    float sample_rate;         /* 8 kHz to 192 kHz. */
    uint32_t max_filter_taps;  /* Longest HRTF filter kept, onset delay included; 0 for 512. Longer filters are truncated. */
    ms_hrtf* hrtf;             /* Optional; retained. NULL uses an analytic sphere head of radius 8.75 cm. */
    ms_virtualizer_params params;
} ms_virtualizer_desc;

/* angle 30, room_mix 0.25, width 1, bass_mono_hz 120, enabled. */
void ms_virtualizer_params_default(ms_virtualizer_params* params);
/* 48 kHz, 512 taps, no HRTF (the sphere head), the default parameters. */
void ms_virtualizer_desc_default(ms_virtualizer_desc* desc);

ms_status ms_virtualizer_create(const ms_virtualizer_desc* desc, ms_virtualizer** virtualizer);
/* Control thread. Out-of-range values are clamped; takes effect, crossfaded, at the next process call. */
ms_status ms_virtualizer_set_params(ms_virtualizer* virtualizer, const ms_virtualizer_params* params);
void ms_virtualizer_get_params(const ms_virtualizer* virtualizer, ms_virtualizer_params* params);
/* Control thread. Retains the set (resampled to the virtualizer's rate when it differs) and releases the previous one. NULL goes back
   to the sphere head. Crossfaded like a parameter change. */
ms_status ms_virtualizer_set_hrtf(ms_virtualizer* virtualizer, ms_hrtf* hrtf);
/* Render thread, in place on io[0] (left) and io[1] (right). Any frame count. */
ms_status ms_virtualizer_process(ms_virtualizer* virtualizer, float* const* io, uint32_t frames);
/* Delay of the virtual-speaker path against the input, in frames: the near ear's onset, which is 1. */
uint32_t ms_virtualizer_latency_frames(const ms_virtualizer* virtualizer);
/* Render thread, between blocks: clears the filter state and history. */
void ms_virtualizer_reset(ms_virtualizer* virtualizer);
void ms_virtualizer_release(ms_virtualizer* virtualizer);

#ifdef __cplusplus
}
#endif

#endif
