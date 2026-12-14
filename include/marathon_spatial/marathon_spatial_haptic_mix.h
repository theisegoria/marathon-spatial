/*
 * Marathon Spatial haptic mix, C API.
 *
 * The control side of a mix for a pair of hand-held actuators, the way an audio mixer treats its buses:
 *   - a bus graph: up to MS_HAPTIC_MIX_MAX_BUSES buses, each with a volume, a priority and a mute;
 *   - sidechain ducks: a source (a haptic bus, or an external level the host gives, such as an audio bus) above its threshold
 *     pulls target buses down by a depth in dB, engaging over attack, holding for hold after the source drops, releasing over
 *     release; overlapping ducks on one bus take the deepest; optionally every active bus also ducks all buses of lower priority;
 *   - snapshots: named sets of per-bus offsets in dB that fade in and out (several stack, weighted), or whose weight the host sets
 *     each update so the haptic mix follows the audio mix's own snapshots;
 *   - reports: a bus's activity offered back to the host as a level, so a big haptic moment can duck the audio mix as well.
 * The result of each update is one linear gain per bus; the host applies it to whatever renders that bus (ramped across its
 * next block). Levels are dB on the host's own scale (an audio mixer's bus activity, or 20 log10 of a voice gain); nothing
 * here knows what an "audio bus" or a "weapon" is beyond the names the host gives.
 *
 * Also here, because they share the mix:
 *   - output-aware bass handoff: per-band gains for the actuators from the listener's audio output (headphones, two speakers,
 *     two speakers and a subwoofer), and a click-free two-band gain stage that applies them to a stereo actuator stream;
 *   - accessibility: a mono fold, and a short directional pulse pattern for a threat the player cannot hear or see.
 *
 * Deterministic, no allocation after create, no locks; one thread owns a mix object. Nothing here opens a device.
 */
#ifndef MARATHON_SPATIAL_HAPTIC_MIX_H
#define MARATHON_SPATIAL_HAPTIC_MIX_H

#include "marathon_spatial.h"
#include "marathon_spatial_speaker_cal.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MS_HAPTIC_MIX_MAX_BUSES 16u
#define MS_HAPTIC_MIX_MAX_DUCKS 32u
#define MS_HAPTIC_MIX_MAX_SNAPSHOTS 16u
#define MS_HAPTIC_MIX_MAX_EXTERNAL 16u
#define MS_HAPTIC_MIX_MAX_REPORTS 8u
#define MS_HAPTIC_MIX_NAME 24u
#define MS_HAPTIC_MIX_SILENT_DB (-120.0f)

/* ---- Bus graph ------------------------------------------------------------------------------------------------------- */
typedef struct ms_haptic_bus_desc {
    char name[MS_HAPTIC_MIX_NAME];
    float volume_db;     /* -96 to +12; -96 or lower is silent */
    uint32_t priority;   /* higher wins; used by the priority duck */
    uint32_t muted;
} ms_haptic_bus_desc;

typedef enum ms_haptic_sidechain {
    MS_HAPTIC_SIDECHAIN_BUS = 0,      /* source is a bus of this graph */
    MS_HAPTIC_SIDECHAIN_EXTERNAL = 1  /* source is an external level (ms_haptic_mix_set_external_activity) */
} ms_haptic_sidechain;

typedef struct ms_haptic_duck_rule {
    uint32_t source_kind;   /* ms_haptic_sidechain */
    uint32_t source;        /* bus or external index */
    uint32_t targets;       /* bit mask of target buses; a bus never ducks itself */
    float threshold_db;     /* the source engages the duck at or above this level */
    float depth_db;         /* gain offset at full engagement, -60 to 0 */
    float attack_s, hold_s, release_s; /* linear engagement ramps (0 is instant); hold keeps it engaged after the source drops */
} ms_haptic_duck_rule;

typedef struct ms_haptic_snapshot {
    char name[MS_HAPTIC_MIX_NAME];
    float bus_offset_db[MS_HAPTIC_MIX_MAX_BUSES]; /* -60 to +12 each */
    float fade_in_s, fade_out_s;
} ms_haptic_snapshot;

typedef struct ms_haptic_report_link {
    uint32_t bus;           /* the bus whose activity is reported */
    uint32_t output;        /* report slot, < MS_HAPTIC_MIX_MAX_REPORTS */
    float threshold_db;     /* below this the link reports nothing (MS_HAPTIC_MIX_SILENT_DB) */
    float offset_db;        /* added to the reported level */
} ms_haptic_report_link;

typedef struct ms_haptic_mix_graph {
    uint32_t bus_count;
    ms_haptic_bus_desc buses[MS_HAPTIC_MIX_MAX_BUSES];
    uint32_t duck_count;
    ms_haptic_duck_rule ducks[MS_HAPTIC_MIX_MAX_DUCKS];
    uint32_t snapshot_count;
    ms_haptic_snapshot snapshots[MS_HAPTIC_MIX_MAX_SNAPSHOTS];
    uint32_t report_count;
    ms_haptic_report_link reports[MS_HAPTIC_MIX_MAX_REPORTS];
    /* Priority duck: a bus at or above priority_threshold_db ducks every bus of lower priority by priority_duck_db. 0 is off. */
    float priority_duck_db;
    float priority_threshold_db;
    float priority_attack_s, priority_release_s;
} ms_haptic_mix_graph;

/* The default graph's buses, in order. */
typedef enum ms_haptic_default_bus {
    MS_HAPTIC_BUS_CUES = 0,       /* must-feel cues: damage, vitals, a threat's direction */
    MS_HAPTIC_BUS_WEAPONS = 1,
    MS_HAPTIC_BUS_IMPACTS = 2,    /* explosions and big hits */
    MS_HAPTIC_BUS_CONTACTS = 3,   /* simulation contacts, footsteps, mechanisms */
    MS_HAPTIC_BUS_AMBIENCE = 4,   /* rumble beds, environment texture */
    MS_HAPTIC_BUS_INTERFACE = 5,
    MS_HAPTIC_DEFAULT_BUS_COUNT = 6
} ms_haptic_default_bus;

/* Six buses at 0 dB (priorities cues 250, weapons 200, impacts 180, interface 120, contacts 100, ambience 40); ducks: cues pull
   ambience -9 dB and contacts -4 dB (attack 5 ms, hold 60 ms, release 250 ms); weapons and impacts pull ambience -6 dB and
   contacts -3 dB (5 ms, 30 ms, 180 ms); one report link: cues, weapons and impacts to slot 0 above -12 dB. No snapshots, no
   external ducks (those name the host's audio buses), priority duck off. */
void ms_haptic_mix_graph_default(ms_haptic_mix_graph* graph);
/* MS_OK when create would accept the graph. */
ms_status ms_haptic_mix_graph_validate(const ms_haptic_mix_graph* graph);

typedef struct ms_haptic_mix ms_haptic_mix;

ms_status ms_haptic_mix_create(const ms_haptic_mix_graph* graph, ms_haptic_mix** out);
void ms_haptic_mix_destroy(ms_haptic_mix* mix);
/* Replaces the graph; engagements and snapshot weights restart from rest. */
ms_status ms_haptic_mix_set_graph(ms_haptic_mix* mix, const ms_haptic_mix_graph* graph);
const ms_haptic_mix_graph* ms_haptic_mix_get_graph(const ms_haptic_mix* mix);
ms_status ms_haptic_mix_set_bus_volume(ms_haptic_mix* mix, uint32_t bus, float volume_db);
/* This update's sidechain levels, dB. They hold until set again; MS_HAPTIC_MIX_SILENT_DB is silence. */
ms_status ms_haptic_mix_set_bus_activity(ms_haptic_mix* mix, uint32_t bus, float level_db);
ms_status ms_haptic_mix_set_external_activity(ms_haptic_mix* mix, uint32_t index, float level_db);
/* Index of a bus or snapshot by name; -1 when absent. */
int32_t ms_haptic_mix_find_bus(const ms_haptic_mix* mix, const char* name);
int32_t ms_haptic_mix_find_snapshot(const ms_haptic_mix* mix, const char* name);
/* Starts the snapshot's own fade in (active nonzero) or out. */
ms_status ms_haptic_mix_activate(ms_haptic_mix* mix, uint32_t snapshot, uint32_t active);
/* Follow mode: the weight is the host's from now on (0 to 1, used as given at the next update, no fade of its own), until
   ms_haptic_mix_activate hands the snapshot back to its own fades. For an audio mixer's snapshot weight, pass it every update. */
ms_status ms_haptic_mix_set_snapshot_weight(ms_haptic_mix* mix, uint32_t snapshot, float weight);

typedef struct ms_haptic_mix_state {
    float bus_gain[MS_HAPTIC_MIX_MAX_BUSES];       /* linear, what to apply */
    float bus_db[MS_HAPTIC_MIX_MAX_BUSES];         /* volume + snapshots + ducks, clamped to -96..+12 */
    float duck_db[MS_HAPTIC_MIX_MAX_BUSES];        /* deepest duck on each bus, <= 0 */
    float snapshot_db[MS_HAPTIC_MIX_MAX_BUSES];
    float snapshot_weight[MS_HAPTIC_MIX_MAX_SNAPSHOTS];
    float duck_engagement[MS_HAPTIC_MIX_MAX_DUCKS];/* 0 to 1 */
    float report_db[MS_HAPTIC_MIX_MAX_REPORTS];    /* MS_HAPTIC_MIX_SILENT_DB when nothing reports */
} ms_haptic_mix_state;

/* Advances dt seconds (0 to 1) with the activities set so far and writes the state (out may be NULL). */
ms_status ms_haptic_mix_update(ms_haptic_mix* mix, float dt, ms_haptic_mix_state* out);
void ms_haptic_mix_get_state(const ms_haptic_mix* mix, ms_haptic_mix_state* out);
/* Engagements, holds and snapshot weights back to rest; activities to silence. */
void ms_haptic_mix_reset(ms_haptic_mix* mix);

/* ---- Output-aware bass handoff ------------------------------------------------------------------------------------- */
/* What the listener hears through. Exactly one of headphones, two speakers, or two speakers and a subwoofer. */
typedef enum ms_haptic_output_kind {
    MS_HAPTIC_OUTPUT_UNKNOWN = 0,          /* nothing is changed: unity gains */
    MS_HAPTIC_OUTPUT_HEADPHONES = 1,
    MS_HAPTIC_OUTPUT_STEREO_SPEAKERS = 2,  /* 2.0 */
    MS_HAPTIC_OUTPUT_SPEAKERS_WITH_SUB = 3 /* 2.1 */
} ms_haptic_output_kind;

typedef struct ms_haptic_output_desc {
    uint32_t kind;                 /* ms_haptic_output_kind */
    uint32_t built_in;             /* 2.0: a laptop's own speakers */
    float measured_cutoff_hz;      /* 2.0: the speakers' measured low cut-off (ms_haptic_speaker_low_cutoff); 0 when unmeasured */
    float virtual_bass_cutoff_hz;  /* 2.0: virtual bass's cut-off when it is on (the speakers are taken to be silent below); 0 off */
    float sub_crossover_hz;        /* 2.1: the bass-management crossover; 0 takes 80 */
} ms_haptic_output_desc;

typedef struct ms_haptic_bass_params {
    float felt_low_hz, felt_high_hz;  /* the body-felt bass band the grips can carry; default 30 and 120 */
    float headphone_low_gain;         /* the grips' low band on headphones, where nothing else is felt; 0 to 2, default 1 */
    float sub_low_gain;               /* the floor: the low band when the room carries all of the felt band; default 0.3 */
    float high_gain;                  /* above the split: texture and impacts, every output; default 1 */
    float assumed_builtin_cutoff_hz;  /* 2.0 with nothing measured: default 160 (the built-in virtual bass cut-off) */
    float assumed_external_cutoff_hz; /* default 90 (the desktop virtual bass cut-off) */
    float min_split_hz, max_split_hz; /* clamp of the band split; default 60 and 200 */
    float sub_reach_hz;               /* how low a subwoofer plays, default 25 */
} ms_haptic_bass_params;

typedef enum ms_haptic_cutoff_source {
    MS_HAPTIC_CUTOFF_NONE = 0,        /* headphones, unknown */
    MS_HAPTIC_CUTOFF_ASSUMED = 1,
    MS_HAPTIC_CUTOFF_VIRTUAL_BASS = 2,
    MS_HAPTIC_CUTOFF_MEASURED = 3,
    MS_HAPTIC_CUTOFF_SUBWOOFER = 4
} ms_haptic_cutoff_source;

typedef struct ms_haptic_band_gains {
    float split_hz;           /* the crossover between the actuators' low and high band */
    float low_gain;           /* below split_hz */
    float high_gain;          /* above */
    float speaker_cutoff_hz;  /* the room's low reach the policy used (0 for headphones) */
    float missing_share;      /* 0 to 1: how much of the felt band the room does not deliver */
    uint32_t cutoff_source;   /* ms_haptic_cutoff_source */
} ms_haptic_band_gains;

void ms_haptic_bass_params_default(ms_haptic_bass_params* params);
/* The policy. missing = log(cut-off / felt_low) / log(felt_high / felt_low), clamped to 0..1 (headphones: 1; a subwoofer reaching
   sub_reach_hz: about 0); low_gain = sub_low_gain + (1 - sub_low_gain) x missing, and headphone_low_gain on headphones.
   split: headphones felt_high_hz; 2.0 the speakers' cut-off; 2.1 the crossover; clamped to min/max_split_hz. params may be NULL. */
ms_status ms_haptic_bass_handoff(const ms_haptic_output_desc* output, const ms_haptic_bass_params* params, ms_haptic_band_gains* out);
/* The speakers' low cut-off from a calibration: the lowest frequency, walking down from 200 Hz, before the two mains' mean
   system response falls drop_db (0 takes 6) under its 200 Hz to 2 kHz mean. MS_ERR_NOT_FOUND when the result holds no mains. */
ms_status ms_haptic_speaker_low_cutoff(const ms_speaker_cal_result* result, float drop_db, float* cutoff_hz);

/* Two-band gain stage on a stereo actuator stream: a Linkwitz-Riley 4th-order crossover at the split, y = low x LR4_low(x) +
   high x LR4_high(x). The two bands sum to an allpass, so equal gains keep the magnitude flat (not the phase: a host that wants
   the stream untouched does not run the stage at all). Gains follow a raised-cosine ramp over ramp_s and the split glides in log
   frequency along it, so a route change never clicks. Any rate from 1 kHz. Process neither locks nor allocates. */
typedef struct ms_haptic_bands ms_haptic_bands;
/* initial may be NULL (unity at 100 Hz). ramp_s 0.001 to 2; 0 takes 0.05. */
ms_status ms_haptic_bands_create(float sample_rate, const ms_haptic_band_gains* initial, float ramp_s, ms_haptic_bands** out);
void ms_haptic_bands_destroy(ms_haptic_bands* bands);
/* Ramps to new gains from the next sample. Gains 0 to 4, split 20 to 0.45 x rate. */
ms_status ms_haptic_bands_set(ms_haptic_bands* bands, const ms_haptic_band_gains* gains);
/* Jumps without a ramp (a fresh stream). */
ms_status ms_haptic_bands_set_now(ms_haptic_bands* bands, const ms_haptic_band_gains* gains);
/* Nonzero while ramping or holding unequal gains (zero: process only applies the crossover's allpass). */
uint32_t ms_haptic_bands_active(const ms_haptic_bands* bands);
/* In place, frames x 2 interleaved. */
ms_status ms_haptic_bands_process(ms_haptic_bands* bands, float* interleaved, uint32_t frames);
void ms_haptic_bands_reset(ms_haptic_bands* bands);

/* ---- Accessibility --------------------------------------------------------------------------------------------------- */
/* Mono haptics: both channels move toward their mean by amount (0 leaves the stream, 1 is full mono). frames x 2 interleaved. */
ms_status ms_haptic_mono_fold(float* interleaved, uint32_t frames, float amount);

typedef struct ms_haptic_direction_params {
    float far_hand;          /* the quieter grip's floor, 0 to 1; default 0.06 (sharper than the bus's own pan) */
    float front_hz, rear_hz; /* burst pitch in front (crisp) and behind (dull); default 190 and 80 */
    float pulse_s, gap_s;    /* each burst and the silence between bursts; default 0.045 and 0.07 */
    float rear_threshold;    /* behind when the direction's forward component is below -this; default 0.25 */
    float min_level, max_level; /* level at urgency 0 and 1; default 0.35 and 0.9 */
    uint32_t mono;           /* mono haptics: both grips equal; the side is told by count (front 1, side 2, behind 3) */
} ms_haptic_direction_params;

typedef struct ms_haptic_direction_cue {
    float left, right;       /* per-grip gains, the louder at 1 */
    uint32_t pulses;         /* front 1, behind 2 (mono: front 1, side 2, behind 3) */
    float frequency_hz, pulse_s, gap_s;
    float level;             /* overall level from urgency */
    float pan, rear;         /* -1 left .. 1 right; 0 front .. 1 straight behind */
} ms_haptic_direction_cue;

void ms_haptic_direction_params_default(ms_haptic_direction_params* params);
/* direction in listener axes (+X right, +Y up, -Z forward), any length; urgency 0 to 1. params may be NULL. A direction with no
   horizontal part is front and centre. */
ms_status ms_haptic_direction_cue_for(ms_vec3 direction, float urgency, const ms_haptic_direction_params* params,
                                      ms_haptic_direction_cue* out);
/* Frames the rendered cue takes at sample_rate. */
uint32_t ms_haptic_direction_cue_frames(const ms_haptic_direction_cue* cue, float sample_rate);
/* Renders the cue (Hann-windowed sine bursts) into frames x 2 interleaved, adding to what is there; frames past the cue untouched. */
ms_status ms_haptic_direction_cue_render(const ms_haptic_direction_cue* cue, float sample_rate, float* interleaved, uint32_t frames);

#ifdef __cplusplus
}
#endif

#endif
