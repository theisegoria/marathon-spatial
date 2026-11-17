/*
 * Marathon Spatial speaker and room calibration for 2.0 and 2.1 desks, C API.
 *
 * One microphone, several positions around the seat. The library makes the test signal (an exponential sweep on each channel in turn,
 * with silence between); the host plays it, records the microphone at the same rate, and hands each recording back. Nothing here opens
 * a device.
 *
 * Each recording is aligned with ms_latency_estimate (GCC-PHAT), deconvolved into one impulse response per channel (spectral division by
 * the sweep, Farina's method), and windowed: a long window for the in-room response, a short one for the direct sound. Recordings are
 * averaged in power, after dropping one that disagrees with the others. From the average come:
 *  - per main speaker, a parametric correction towards a target curve (flat, with an optional tilt, or an in-room preset), fitted on a
 *    1/6-octave smoothed response, boosting at most 6 dB, cutting mostly below the room-mode region, and leaving everything above 10 kHz
 *    alone. It is an ms_output_eq, so it goes straight into ms_engine_set_output_eq;
 *  - a level trim and a delay for each speaker, so both arrive together at the same level;
 *  - with a subwoofer, its level, polarity and delay chosen so that it sums with the mains around the crossover;
 *  - an optional speaker plant for the crosstalk canceller (ms_engine_set_crosstalk_speakers): each speaker's remaining magnitude, held
 *    to 6 dB, and its delay.
 *
 * Measured on synthetic rooms only so far: never with a real microphone.
 */
#ifndef MARATHON_SPATIAL_SPEAKER_CAL_H
#define MARATHON_SPATIAL_SPEAKER_CAL_H

#include "marathon_spatial.h"
#include "marathon_spatial_eq.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MS_SPEAKER_CAL_MAX_CHANNELS 3u
#define MS_SPEAKER_CAL_MAX_POSITIONS 9u
/* Every curve is on one log grid: grid_hz[i] = 20 x 2^(i / 12), 20 Hz to 20.48 kHz in twelfths of an octave. */
#define MS_SPEAKER_CAL_GRID 121u

/* The test signal. Channels are interleaved: 0 left, 1 right, 2 the subwoofer. Each channel in turn plays one sweep, then silence. */
typedef struct ms_speaker_cal_signal {
    float sample_rate;    /* 8000 to 192000 */
    uint32_t channels;    /* 2 (L, R) or 3 (L, R, subwoofer) */
    float sweep_seconds;  /* each sweep, 0.25 to 10. Default 2. Longer is quieter per frequency and gains SNR */
    float gap_seconds;    /* silence after each sweep, 0.3 to 5: longer than the room's decay. Default 1 */
    float lead_seconds;   /* silence before the first sweep, where the noise floor is read, 0.1 to 5. Default 0.5 */
    float low_hz;         /* sweep start, 10 to 200. Default 20 */
    float high_hz;        /* sweep end for the mains, up to 0.45 x rate. Default 20000 (or 0.45 x rate) */
    float sub_high_hz;    /* sweep end for the subwoofer, 100 to high_hz. Default 2000 */
    float level;          /* peak of each sweep, 0.01 to 1. Default 0.25 */
} ms_speaker_cal_signal;

void ms_speaker_cal_signal_default(ms_speaker_cal_signal* signal, float sample_rate, uint32_t channels);
/* Frames of the test signal; 0 for an invalid description. */
uint32_t ms_speaker_cal_signal_frames(const ms_speaker_cal_signal* signal);
/* Frames each recording should hold: the signal and max_latency_seconds (0 takes 0.5) of output-to-input latency after it. */
uint32_t ms_speaker_cal_recording_frames(const ms_speaker_cal_signal* signal, float max_latency_seconds);
/* Writes frames x channels interleaved samples; frames must be ms_speaker_cal_signal_frames. */
ms_status ms_speaker_cal_generate(const ms_speaker_cal_signal* signal, float* interleaved, uint32_t frames);

/* A calibration session: it keeps what it measured from each recording. Not thread-safe; any thread. */
typedef struct ms_speaker_cal ms_speaker_cal;

ms_status ms_speaker_cal_create(const ms_speaker_cal_signal* signal, ms_speaker_cal** out);
void ms_speaker_cal_destroy(ms_speaker_cal* cal);

/* What one recording gave, for a UI that shows each take as it comes in. */
typedef struct ms_speaker_cal_take {
    float latency_s;      /* GCC-PHAT output-to-input latency of the whole signal */
    float confidence;     /* its peak over the runner-up; under 3 the take is unreliable */
    float arrival_s[MS_SPEAKER_CAL_MAX_CHANNELS]; /* each channel's impulse-response peak after its sweep started */
    float snr_db[MS_SPEAKER_CAL_MAX_CHANNELS];    /* each sweep's level over the noise in the lead silence */
} ms_speaker_cal_take;

/* Adds a mono recording, made at the signal's rate, starting no later than playback (latency is found). frames at least
   ms_speaker_cal_signal_frames; ms_speaker_cal_recording_frames is safe. take may be NULL. MS_ERR_NOT_FOUND for a silent recording or
   one the signal cannot be found in; MS_ERR_LIMIT_REACHED past MS_SPEAKER_CAL_MAX_POSITIONS. Takes 10 to 100 ms per recording. */
ms_status ms_speaker_cal_add_recording(ms_speaker_cal* cal, const float* mono, uint32_t frames, ms_speaker_cal_take* take);
/* Drops the last recording (a take the user wants to redo). MS_ERR_NOT_FOUND when there is none. */
ms_status ms_speaker_cal_remove_last(ms_speaker_cal* cal);
uint32_t ms_speaker_cal_recording_count(const ms_speaker_cal* cal);

typedef enum ms_speaker_cal_target {
    MS_SPEAKER_CAL_TARGET_FLAT = 0,    /* flat, plus tilt_db_per_octave */
    MS_SPEAKER_CAL_TARGET_IN_ROOM = 1  /* a gentle in-room curve of the Harman-like shape: about +4 dB of bass below 100 Hz, falling about
                                          0.8 dB per octave above 1 kHz (the library's own data, not a published measurement); plus tilt */
} ms_speaker_cal_target;

typedef struct ms_speaker_cal_params {
    ms_speaker_cal_target target;
    float tilt_db_per_octave; /* added to the target about 1 kHz, -1.5 to 0.5. Default 0 */
    float smoothing_octaves;  /* fractional-octave smoothing of what the correction is fitted to, 1/6 to 1/3. Default 1/6 */
    float max_boost_db;       /* the most the correction raises any frequency, 0 to 6. Default 6 */
    float modal_hz;           /* below this, the room-mode region, the correction cuts but barely boosts, 80 to 400. Default 250 */
    float modal_boost_db;     /* the boost allowed there, 0 to 3. Default 1 */
    float max_cut_db;         /* the deepest cut, 3 to 20. Default 12 */
    float max_hz;             /* no correction above this, 2000 to 20000. Default 10000 */
    float crossover_hz;       /* 2.1: the bass-management crossover the engine will use (ms_bass_management), 40 to 300. Default 80 */
    uint32_t max_filters;     /* filters per speaker, 1 to MS_MAX_OUTPUT_EQ. Default 16 */
} ms_speaker_cal_params;

void ms_speaker_cal_params_default(ms_speaker_cal_params* params);

typedef struct ms_speaker_cal_result {
    uint32_t channels;
    uint32_t recordings;          /* recordings given */
    uint32_t rejected_mask;       /* bit i: recording i was left out (disagreed with the others, low SNR or unsure alignment) */
    float grid_hz[MS_SPEAKER_CAL_GRID];
    /* Per channel (L, R, sub): the in-room response, power-averaged over the kept recordings, smoothed by smoothing_octaves, dB. */
    float measured_db[MS_SPEAKER_CAL_MAX_CHANNELS][MS_SPEAKER_CAL_GRID];
    /* Per channel: the direct sound alone (a 5 ms window), meaningful above about 500 Hz. */
    float direct_db[MS_SPEAKER_CAL_MAX_CHANNELS][MS_SPEAKER_CAL_GRID];
    /* Per recording and channel, 1/3-octave smoothed: the spread between positions. */
    float position_db[MS_SPEAKER_CAL_MAX_POSITIONS][MS_SPEAKER_CAL_MAX_CHANNELS][MS_SPEAKER_CAL_GRID];
    /* Per main speaker as the engine plays it: with 2.1 its channel's sum with the subwoofer after alignment, else the speaker alone. The
       correction is fitted to this. */
    float system_db[2][MS_SPEAKER_CAL_GRID];
    float target_db[2][MS_SPEAKER_CAL_GRID];      /* the target at the level of system_db */
    float correction_db[2][MS_SPEAKER_CAL_GRID];  /* the response of eq[i]'s filters (without its preamp) */
    float corrected_db[2][MS_SPEAKER_CAL_GRID];   /* system_db + correction_db + trim_db: the prediction */
    ms_output_eq eq[2];       /* per main speaker; preamp = level trim minus shared headroom for the largest boost */
    ms_output_eq shared_eq;   /* one correction for both, for the engine's single output EQ: fitted to the mean of the two */
    float trim_db[MS_SPEAKER_CAL_MAX_CHANNELS];  /* level trims, all at most 0 for the mains; [2] is the subwoofer's sub_gain_db */
    float delay_s[MS_SPEAKER_CAL_MAX_CHANNELS];  /* delay to add to each channel so all arrive together; the smallest is 0 */
    float arrival_s[MS_SPEAKER_CAL_MAX_CHANNELS];/* median arrival after each sweep starts, over the kept recordings */
    uint32_t sub_inverted;        /* 2.1: invert the subwoofer */
    float sub_relative_delay_s;   /* 2.1: the subwoofer's delay against the mains chosen (negative: the mains are delayed) */
    float crossover_loss_db;      /* 2.1: mean shortfall of the summed response from a perfectly in-phase sum, crossover/2 to x2 */
    float crossover_loss_before_db; /* the same with no polarity change and no delay */
    float latency_s;              /* median output-to-input latency */
    float snr_db;                 /* worst channel's median SNR */
    float consistency_db;         /* median RMS difference of the kept recordings from their average, 100 Hz to 10 kHz */
    float quality;                /* 0 to 1, from SNR, consistency and how many recordings were kept */
} ms_speaker_cal_result;

/* Analyses the recordings so far (at least one; three or more for outlier rejection). MS_ERR_NOT_FOUND with none usable. */
ms_status ms_speaker_cal_analyse(const ms_speaker_cal* cal, const ms_speaker_cal_params* params, ms_speaker_cal_result* result);

/* The crosstalk canceller's speaker plant: each main speaker's remaining magnitude on the calibration grid (within 6 dB) and its delay
   (within 10 ms). The canceller multiplies its model of each speaker's paths by this; its regulariser is unchanged. */
typedef struct ms_speaker_plant {
    float delay_s[2];
    float magnitude_db[2][MS_SPEAKER_CAL_GRID];
} ms_speaker_plant;

/* The plant from a calibration. eq_applied: the per-speaker eq is on the output, so only what it leaves is passed; delays_applied: the
   host delays the speakers by delay_s, so no delay is passed. Magnitudes are relative to the two speakers' mean over 200 Hz to 7 kHz. */
ms_status ms_speaker_cal_plant(const ms_speaker_cal_result* result, uint32_t eq_applied, uint32_t delays_applied, ms_speaker_plant* plant);

/* Designs the engine's crosstalk canceller with this speaker plant from now on, re-designing the current one; NULL goes back to ideal
   speakers. MS_ERR_INVALID_ARGUMENT for magnitudes beyond 6 dB or delays beyond 10 ms. */
ms_status ms_engine_set_crosstalk_speakers(ms_engine* engine, const ms_speaker_plant* plant);

/* Per-speaker correction on the engine's output, for what one output EQ shared by both channels cannot do: each speaker's own filters,
   level, polarity and delay. Filters run on the finished pair after ms_engine_set_output_eq's correction, before dynamics and bass
   management (so a subwoofer fed from the pair gets the bass part); delay, trim and polarity run on each output channel after bass
   management, before the limiter. */
#define MS_SPEAKER_CORRECTION_MAX_FILTERS 16u
typedef struct ms_speaker_channel_correction {
    uint32_t count;                                       /* filters; the subwoofer's (channel 2) are ignored */
    ms_eq_filter filters[MS_SPEAKER_CORRECTION_MAX_FILTERS];
    float trim_db;                                        /* within 24 dB */
    float delay_s;                                        /* 0 to 0.02, fractional samples allowed */
    uint32_t invert;                                      /* nonzero flips the polarity */
} ms_speaker_channel_correction;

typedef struct ms_speaker_correction {
    ms_speaker_channel_correction channel[MS_SPEAKER_CAL_MAX_CHANNELS];  /* left, right, subwoofer */
} ms_speaker_correction;

/* The correction a calibration found: each main's eq (its preamp as the trim), every channel's delay, and for 2.1 the subwoofer's
   level, polarity and delay (then leave ms_bass_management.sub_gain_db at 0: the level is here). */
ms_status ms_speaker_correction_from_cal(const ms_speaker_cal_result* result, ms_speaker_correction* correction);

/* Takes effect at the next block, without allocating on the render side; a changed delay restarts that channel's delay line. NULL turns
   it off, as an engine starts; off, the output is bit-identical. MS_ERR_INVALID_ARGUMENT out of range, MS_ERR_UNSUPPORTED on an
   engine created with a speaker layout. */
ms_status ms_engine_set_speaker_correction(ms_engine* engine, const ms_speaker_correction* correction);

#ifdef __cplusplus
}
#endif

#endif
