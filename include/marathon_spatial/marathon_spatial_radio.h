/*
 * Marathon Spatial radio voice, C API.
 *
 * What a voice sounds like through a hand-held radio, a helmet comms set or a small device speaker: a band-limited channel
 * (a fourth-order Butterworth high-pass and low-pass, 300 Hz to 3 kHz by default, about the speech band of narrowband voice
 * radio), a little soft clipping from an overdriven transmitter or a small driver, a carrier hiss while the channel is open, and
 * the squelch: a short burst of band-limited noise when the channel opens (key-up) and a longer one when it closes (key-down),
 * after which the hiss stops. Every one of these is a parameter, so a host or a tool can set it as data.
 *
 * Two ways to use it:
 *   - streaming (a voice line spoken now): ms_radio_key(r, 1) when the transmission starts, ms_radio_process on each block,
 *     ms_radio_key(r, 0) when it ends (the closing burst then plays out over the next blocks);
 *   - a whole clip (a cooked bank sound): ms_radio_voice_clip, which keeps the clip's length: the opening burst lies over its
 *     first milliseconds and the closing burst over its last, so a host that knows the clip's duration need not change it.
 *
 * Deterministic: the noise comes from a seeded generator, so the same input and parameters give the same output. One thread
 * calls everything on one ms_radio; process neither locks nor allocates. Nothing here opens a device.
 */
#ifndef MARATHON_SPATIAL_RADIO_H
#define MARATHON_SPATIAL_RADIO_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_radio ms_radio;

typedef struct ms_radio_params {
    float low_hz;           /* Band's lower edge (fourth-order Butterworth high-pass). 300. */
    float high_hz;          /* Band's upper edge (fourth-order Butterworth low-pass). 3000. */
    float drive;            /* Gain into the soft clipper (tanh), 1 to 20. 3. */
    float distortion;       /* Share of the clipped signal in the output, 0 (clean) to 1. 0.3. */
    float hiss_db;          /* Carrier hiss while the channel is open: its RMS out of the band, dB re full scale. -46. At or below -120: none. */
    float squelch_db;       /* Squelch bursts at their peak: RMS out of the band, dB re full scale. -16. At or below -120: no bursts. */
    float squelch_open_ms;  /* Length of the opening burst. 40. */
    float squelch_close_ms; /* Length of the closing burst (the familiar tail). 110. */
    float output_gain;      /* Linear gain after everything. 1. */
    uint32_t seed;          /* Noise seed. */
} ms_radio_params;

void ms_radio_params_default(ms_radio_params* params);
/* Sanitises params: values outside their ranges are clamped, non-finite ones take the default. high_hz is kept above low_hz and
   below 0.45 of the rate. params may be null for the default. */
ms_status ms_radio_create(float sample_rate, const ms_radio_params* params, ms_radio** radio);
void ms_radio_destroy(ms_radio* radio);
/* Takes effect at the next process call. Filter state is kept, so a change of band glides rather than clicks. */
ms_status ms_radio_set_params(ms_radio* radio, const ms_radio_params* params);
void ms_radio_reset(ms_radio* radio);
/* open 1: the channel opens (opening burst, then hiss); open 0: it closes (closing burst, then silence from the channel). */
ms_status ms_radio_key(ms_radio* radio, int open);
/* In place, mono. The voice passes whether or not the channel is keyed; the key only adds the hiss and the bursts. */
ms_status ms_radio_process(ms_radio* radio, float* mono, uint32_t frames);
/* A whole clip, mono, length kept: keyed open at its first frame and closed so that the closing burst ends with its last frame
   (bursts are shortened to fit a short clip). in and out may be the same buffer. */
ms_status ms_radio_voice_clip(float sample_rate, const ms_radio_params* params, const float* in, uint32_t frames, float* out);
/* The band filter's designed magnitude at hz, in dB (no clipper, no noise). */
float ms_radio_response_db(const ms_radio* radio, float hz);

#ifdef __cplusplus
}
#endif

#endif
