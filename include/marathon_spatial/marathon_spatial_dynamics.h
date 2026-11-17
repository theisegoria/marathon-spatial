/*
 * Marathon Spatial output dynamics, C API.
 *
 * Three things on a finished output, for games:
 *   - A look-ahead compressor (RMS detector, soft knee, attack and release, makeup gain) with presets: cinematic, night mode
 *     (quiet passages up and loud ones down, for late play at low volume) and small speakers. Its gain is one gain for every
 *     channel, never per ear or per speaker, and its detector reads the mid signal (the channels' mean), so the level and time
 *     differences between the ears that place a sound are left exactly as they were.
 *   - A loudness meter per ITU-R BS.1770-4: K-weighting, momentary (400 ms), short-term (3 s) and gated integrated loudness,
 *     readable from any thread. Every channel has weight 1 (the standard's surround weight of 1.41 is not applied).
 *   - Optional loudness normalisation toward a target (for example -16 or -23 LUFS) from the short-term loudness before it,
 *     moving over seconds and limited to a range.
 *
 * The compressor delays the signal by its look-ahead while it is on. Turning it on or off glides over 100 ms: the delay moves
 * between 0 and the look-ahead (the delay line is fed while off) and the gain between unity and the compressor's, so nothing
 * dips; pitch bends by look-ahead / 100 ms (5 % at 5 ms) for that time.
 * One thread calls process; any other may change parameters or read the meter; none of them waits. process neither locks nor
 * allocates. Nothing here opens a device.
 */
#ifndef MARATHON_SPATIAL_DYNAMICS_H
#define MARATHON_SPATIAL_DYNAMICS_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_dynamics ms_dynamics;

typedef struct ms_dynamics_params {
    float threshold_db;       /* Detector level (RMS of the mid signal, dBFS) where compression starts. -80 to 0. */
    float ratio;              /* Input dB per output dB above the threshold. 1 (none) to 30. */
    float knee_db;            /* Width of the soft knee, centred on the threshold. 0 to 30. */
    float attack_ms;          /* Gain reduction time constant. 0.1 to 500. */
    float release_ms;         /* Recovery time constant. 1 to 5000. */
    float makeup_db;          /* Gain after compression. -24 to 30. */
    float lookahead_ms;       /* Delay of the signal against its detector. 0 to 10. */
    float rms_ms;             /* Detector averaging time. 0.5 to 200. */
    int32_t normalise;        /* Non-zero: loudness normalisation on. */
    float target_lufs;        /* Normalisation target. -40 to -5. */
    float normalise_seconds;  /* Normalisation time constant. 0.5 to 120. */
    float max_boost_db;       /* Most normalisation gain. 0 to 30. */
    float max_cut_db;         /* Most normalisation cut. 0 to 30. */
} ms_dynamics_params;

typedef enum ms_dynamics_preset {
    MS_DYNAMICS_OFF = 0,             /* Ratio 1, no makeup, no look-ahead, no normalisation: the signal unchanged. */
    MS_DYNAMICS_CINEMATIC = 1,       /* Light: threshold -24 dB, ratio 2, 3 dB makeup. */
    MS_DYNAMICS_NIGHT = 2,           /* Strong: threshold -40 dB, ratio 4, 14 dB makeup. Quiet passages up, loud ones down. */
    MS_DYNAMICS_SMALL_SPEAKERS = 3,  /* Threshold -30 dB, ratio 3, 8 dB makeup, quick: denser for laptop and controller speakers. */
    MS_DYNAMICS_PRESET_COUNT = 4
} ms_dynamics_preset;

/* Loudness of the output, LUFS. -INFINITY until there is anything to read (and integrated stays so until a 400 ms block passes
   the -70 LUFS gate). The gains are the dynamics' own: compressor gain reduction (0 or negative, without makeup) and the
   normalisation gain, both dB. */
typedef struct ms_loudness {
    float momentary_lufs;
    float short_term_lufs;
    float integrated_lufs;
    float gain_reduction_db;
    float normalisation_db;
} ms_loudness;

/* The preset's parameters (normalisation off, target -23 LUFS, 10 s, +12/-12 dB). */
ms_status ms_dynamics_params_preset(ms_dynamics_preset preset, ms_dynamics_params* params);
/* MS_OK when every field is finite and in its range; MS_ERR_INVALID_ARGUMENT otherwise. */
ms_status ms_dynamics_params_validate(const ms_dynamics_params* params);

/* channels is the most channels process will be given (1 to 32). The dynamics start off; the meter always runs. */
ms_status ms_dynamics_create(float sample_rate, uint32_t channels, ms_dynamics** dynamics);
void ms_dynamics_destroy(ms_dynamics* dynamics);
/* Control thread. NULL turns the dynamics off. Takes effect at the next process call. */
ms_status ms_dynamics_set_params(ms_dynamics* dynamics, const ms_dynamics_params* params);
/* Render thread, in place, on channel_count channels (at most the count it was made for). Off, it only meters: the samples are
   not touched. */
ms_status ms_dynamics_process(ms_dynamics* dynamics, float* const* channels, uint32_t channel_count, uint32_t frames);
/* Any thread. */
ms_status ms_dynamics_get_loudness(const ms_dynamics* dynamics, ms_loudness* loudness);
/* Any thread: the meter starts again (integrated, momentary and short-term) at the next process call. */
void ms_dynamics_reset_loudness(ms_dynamics* dynamics);

/* Dynamics on an engine's finished output, after virtual bass and before bass management's split and the limiter. NULL turns
   it off, which is how an engine starts. Any thread; takes effect at the next block. The meter reads the output there always. */
ms_status ms_engine_set_dynamics(ms_engine* engine, const ms_dynamics_params* params);
ms_status ms_engine_get_loudness(ms_engine* engine, ms_loudness* loudness);
ms_status ms_engine_reset_loudness(ms_engine* engine);

#ifdef __cplusplus
}
#endif

#endif
