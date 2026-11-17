/*
 * Marathon Spatial room floor, C API.
 *
 * On headphones a dry sound sits inside the head; a little of a plausible room brings it out (Best et al. 2020). The room floor is
 * that little: a quiet, short late tail, like a furnished living room, under whatever reverb the scene has. Its two ears are
 * coherent below about 500 Hz and diverge above, as a diffuse field around a head does, so the tail sounds around you, not in
 * the middle. A dry scene gets a room; a reverberant one hardly changes, because the floor sits well under its own tail.
 *
 * Use it as a bus processor (ms_bus_set_processor with ms_room_floor_process): it adds its tail to the bus in place. One render
 * thread processes; one control thread may change parameters; neither waits. Nothing here allocates after creation.
 */
#ifndef MARATHON_SPATIAL_ROOM_H
#define MARATHON_SPATIAL_ROOM_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ms_room_floor ms_room_floor;

typedef struct ms_room_floor_params {
    float level_db;        /* The tail's level against the dry sound, -40 to +10. Default -18. Below -39 is off. */
    float rt60_seconds;    /* Mid-band decay, 0.1 to 1.5. Default 0.35, a furnished room. */
    float high_damping;    /* How much faster the top decays than the middle, 1 to 4. Default 2. */
    float predelay_ms;     /* Before the tail starts, 0 to 40. Default 8. */
    float low_cut_hz;      /* Nothing below this enters the room, 20 to 400. Default 150. */
    /* Added 17 November 2026 for room matching (ms_room_floor_params_from_room fills them). The defaults leave the floor exactly as
       it was, sample for sample. */
    float early_density;   /* Early reflections before the tail, 0 to 1: 0 (default) none, 1 sixteen lateral taps. */
    float size_scale;      /* The delay lines' lengths against the default furnished room, 0.5 to 2.5. Default 1. */
    int32_t mid_band_rt60; /* Nonzero: rt60_seconds is the mid-band decay (the 500 Hz and 1 kHz octaves, as T30 reads it), the
                              damping compensated for. 0 (default): the original design, where it is the decay with no damping. */
} ms_room_floor_params;

void ms_room_floor_params_default(ms_room_floor_params* params);
ms_status ms_room_floor_create(float sample_rate, const ms_room_floor_params* params, ms_room_floor** room);
void ms_room_floor_destroy(ms_room_floor* room);
ms_status ms_room_floor_set_params(ms_room_floor* room, const ms_room_floor_params* params);
/* An ms_bus_processor: user is the ms_room_floor. Adds the tail to left and right in place. frames up to 4096 per call. */
void ms_room_floor_process(void* room, float* left, float* right, uint32_t frames, uint64_t frame);
void ms_room_floor_reset(ms_room_floor* room);

/* The late tail's interaural coherence in six octave bands (centres in ms_room_coherence_hz, the same as ms_late_coherence_hz): give it
   the listener's HRTF set's diffuse-field coherence (ms_hrtf_diffuse_coherence at those centres) and the tail reaches the ears as a
   diffuse field around that head would. NULL (the default) returns to the original fixed 500 Hz crossover. Early reflections keep their
   own lateral cues. Any control thread; heard from the next process call. */
#define MS_ROOM_COHERENCE_BANDS 6
extern const float ms_room_coherence_hz[MS_ROOM_COHERENCE_BANDS];
ms_status ms_room_floor_set_coherence(ms_room_floor* room, const float* coherence);

/*
 * Match my room. Externalisation on headphones drops when the rendered room disagrees with the room the listener sits in (the room
 * divergence effect, Werner et al. 2016); the cues that carry it are the direct-to-reverberant ratio (DRR) and the interaural
 * cross-correlation (IACC) of the reverberation (Catic et al., JASA 2015; Choe and Choi, JASA). So the floor can take the listener's
 * room: its mid-band RT60, the DRR a source at the listening distance would have, how dense its early reflections are, and how much
 * faster its top decays. A preset gives a typical room; ms_room_floor_fit_from_ir reads one from a measured impulse response.
 *
 * Head tracking (ms_room_floor_params_from_room's head_tracked): with the head tracked, the dynamic cues of a world-fixed source carry
 * much of externalisation (Brimijoin et al. 2013; Hendrickx et al., JASA 2017) and DRR weighs less (Choe and Choi), so the floor is
 * MS_ROOM_HEAD_TRACKED_DRR_OFFSET_DB drier, never drier than MS_ROOM_TRACKED_DRR_CEILING_DB. Without it, reverberation is the main cue
 * left, so the floor keeps the room's DRR and never goes drier than MS_ROOM_UNTRACKED_DRR_CEILING_DB. The IACC (coherence) is matched
 * either way. These offsets are a design rule read from the literature's direction, not a fitted model; nothing has been listened to.
 */
#define MS_ROOM_HEAD_TRACKED_DRR_OFFSET_DB 3.0f
#define MS_ROOM_UNTRACKED_DRR_CEILING_DB 12.0f
#define MS_ROOM_TRACKED_DRR_CEILING_DB 15.0f

typedef enum ms_room_preset {
    MS_ROOM_PRESET_DEFAULT = 0,         /* no matching: the original floor (ms_room_floor_params_default) */
    MS_ROOM_PRESET_TREATED_STUDIO = 1,  /* RT60 0.25 s, DRR +8 dB, sparse early reflections, near-flat top */
    MS_ROOM_PRESET_LIVING_ROOM = 2,     /* RT60 0.5 s, DRR +1 dB */
    MS_ROOM_PRESET_BEDROOM = 3,         /* RT60 0.4 s, DRR +3 dB, soft furnishings: a dull top */
    MS_ROOM_PRESET_OFFICE = 4,          /* RT60 0.6 s, DRR 0 dB, hard surfaces: dense early reflections, a bright top */
    MS_ROOM_PRESET_LARGE_ROOM = 5,      /* RT60 1.0 s, DRR -3 dB, long delays */
    MS_ROOM_PRESET_COUNT = 6
} ms_room_preset;

typedef struct ms_room_descriptor {
    float rt60_seconds;   /* Mid-band decay (500 Hz and 1 kHz octaves), 0.2 to 1.2. */
    float drr_db;         /* Direct-to-reverberant ratio at the listening distance, -6 to +20 dB. */
    float early_density;  /* Early-reflection density, 0 to 1. */
    float brightness;     /* RT60 at 5 kHz over the mid-band RT60, 0.25 to 1. */
    float volume_m3;      /* Size class, 10 to 600 cubic metres: sets the delay lengths and the gap before the tail. */
} ms_room_descriptor;

/* MS_ROOM_PRESET_DEFAULT has no room; it returns MS_ERR_INVALID_ARGUMENT, as does an unknown preset. */
ms_status ms_room_descriptor_preset(ms_room_preset preset, ms_room_descriptor* room);
/* The floor's parameters for a room. level_db becomes minus the DRR (after the head-tracking rule), up to +10; the floor's impulse
   response then has the room's mid-band RT60 and DRR. low_cut_hz keeps its default. */
ms_status ms_room_floor_params_from_room(const ms_room_descriptor* room, int head_tracked, ms_room_floor_params* params);

typedef struct ms_room_ir_analysis {
    float rt60_seconds;   /* Mid-band (mean of the 500 Hz and 1 kHz octaves): T30 where the decay has 35 dB of range, else T20. */
    float t20_seconds;    /* Mid-band T20 and T30 (Schroeder backward integration, ISO 3382-1 ranges); 0 when out of range. */
    float t30_seconds;
    float edt_seconds;    /* Mid-band early decay time. */
    float drr_db;         /* Energy within 1 ms before to 2.5 ms after the peak, against everything after. */
    float brightness;     /* T20 of the 5 kHz octave over the mid-band RT60. */
} ms_room_ir_analysis;

/* Reads a room from a recorded impulse response (one channel, the host's samples; the library opens no device). Noise after the decay
   is estimated from the last tenth and excluded (a simplified Lundeby truncation with Chu's subtraction). Fills analysis and/or room
   (either may be NULL): early_density is not measured and is set to 0.6; volume_m3 is inferred from the RT60. Needs at least 0.3 s at
   16 to 384 kHz and a decay with 25 dB of range; otherwise MS_ERR_INVALID_ARGUMENT. Not real-time: it allocates. */
ms_status ms_room_floor_fit_from_ir(const float* ir, uint32_t frames, float sample_rate, ms_room_ir_analysis* analysis,
                                    ms_room_descriptor* room);

#ifdef __cplusplus
}
#endif

#endif
