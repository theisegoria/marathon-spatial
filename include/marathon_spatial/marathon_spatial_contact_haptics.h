/*
 * Marathon Spatial contact haptics, C API.
 *
 * Vibration synthesised from a physics simulation's contacts, for a pair of wide-band actuators held in the hands (the voice
 * coils in a DualSense's grips). Where the audio-to-haptics converter (marathon_spatial_haptics.h) turns a sound into
 * vibration, this renders the contact itself: what the hands feel is the physics, not a picture of the sound.
 *
 * Three kinds of input, each with the two material classes in contact:
 *   impact      an impulse (N s), optionally the Hertz contact time and the struck body's own modes (frequency, relative
 *               amplitude at the contact point, decay). It renders a transient whose pitch and length follow the contact
 *               time (harder pairs and harder hits: shorter contact, brighter and shorter transient), plus the body's modes
 *               that lie in the touch band (below about 500 Hz), each ringing with its own decay;
 *   scrape      a continuous contact with slip speed and normal force: a stick-slip force sawtooth whose rate is slip speed
 *               over the pair's grain length, its regularity set by the pair's irregularity;
 *   roll        a continuous contact with rolling speed and radius: a periodic ripple at speed over the ripple wavelength,
 *               modulated once per turn by out-of-roundness.
 *
 * Equal felt intensity. Every synthesised component carries an intended strength; its drive level is that strength times
 * a gain from the embedded vibrotactile threshold curve (ms_contact_haptics_threshold_db), so components of the same
 * intended strength sit the same number of dB above threshold whatever their frequency. The curve and its provenance are
 * described at ms_contact_haptics_threshold_db.
 *
 * Parameters are data. Each row of a table is keyed by a material class ("sheet_metal"), a class pair ("sheet_metal__concrete")
 * or "generic"; a missing pair falls back, counted, through: the pair in either order, the softer class with the generic
 * partner, the softer class alone, the harder class alone, generic. Softer is the lower `hardness` of the two class rows (the
 * softer body sets the contact's stiffness and duration in Hertz contact). The table text format is at
 * ms_contact_haptics_load_table. ms_contact_haptics_bank_name builds the matching sound bank name,
 * contact.<kind>.<classA>__<classB>.<light|medium|heavy>.
 *
 * Threading: single owner. One thread submits events and renders. Creation and table loading allocate; submit and render
 * never allocate, lock or touch a device, and are deterministic (the same calls give the same bits). Renders at any rate
 * from 2 kHz to 192 kHz; every component is held under 0.45 of the rate, so the 3 kHz report stream renders directly.
 */
#ifndef MARATHON_SPATIAL_CONTACT_HAPTICS_H
#define MARATHON_SPATIAL_CONTACT_HAPTICS_H

#include "marathon_spatial.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MS_CONTACT_HAPTICS_MAX_MODES 8u
#define MS_CONTACT_HAPTICS_NAME_LENGTH 48u

typedef struct ms_contact_haptics ms_contact_haptics;

/* One table row. Start from ms_contact_pair_params_default and change any field. */
typedef struct ms_contact_pair_params {
    float hardness;                /* 0 soft .. 1 hard; decides the softer class in the fallback chain */
    float reference_impulse_ns;    /* impulse felt at "medium": strength = tanh(impulse / reference) */
    float impact_gain;             /* transient level at full strength */
    float transient_hz;            /* transient pitch at the reference impulse when no contact time is given */
    float transient_ms;            /* transient decay time constant at the reference impulse, same condition */
    float contact_brightness;      /* with a contact time T: transient pitch = contact_brightness / T, decay = 1.5 T + transient_ms / 4 */
    float impulse_exponent;        /* without T: pitch x (J/Jref)^e, decay x (J/Jref)^-e (Hertz: T ~ v^-1/5, so 0.2) */
    float body_gain;               /* level of the body's own modes at full strength */
    float body_decay_scale;        /* multiplies each mode's decay time (the grip's own damping) */
    float scrape_gain;
    float scrape_grain_m;          /* stick-slip spacing: rate = slip speed / grain */
    float scrape_irregularity;     /* 0 periodic stick-slip .. 1 random intervals and heights */
    float scrape_reference_speed;  /* m/s felt as full scrape strength (strength grows as the square root of speed) */
    float reference_force_n;       /* normal force felt as full strength, scrape and roll */
    float roll_gain;
    float roll_ripple_m;           /* surface ripple wavelength under a rolling body: rate = speed / ripple */
    float roll_reference_speed;    /* m/s */
    float roll_out_of_round;       /* once-per-turn modulation depth, 0..1 */
} ms_contact_pair_params;

void ms_contact_pair_params_default(ms_contact_pair_params* params);

typedef enum ms_contact_drive_domain {
    MS_CONTACT_DRIVE_ACCELERATION = 0, /* the actuator is mass-controlled: drive sets acceleration (a voice coil above resonance) */
    MS_CONTACT_DRIVE_DISPLACEMENT = 1  /* drive sets displacement (stiffness-controlled, below resonance) */
} ms_contact_drive_domain;

typedef struct ms_contact_haptics_config {
    uint32_t max_impacts;          /* impact voices; the quietest is replaced when full. 1..64 */
    uint32_t max_contacts;         /* continuous contacts. 1..64 */
    uint32_t max_table_rows;       /* table capacity. 1..1024 */
    float full_scale;              /* output amplitude of strength 1 at 250 Hz */
    float weighting;               /* 0 flat drive, 1 the full equal-felt curve; in between scales its dB */
    float max_boost_db;            /* most the curve may raise a component over the 250 Hz reference */
    ms_contact_drive_domain domain;
    float band_top_hz;             /* nothing is synthesised above this (touch band edge); body modes above it are dropped */
    float far_hand_floor;          /* panned output: the quiet hand keeps this share */
    float contact_hold_seconds;    /* a continuous contact not updated for this long fades out */
    float smoothing_ms;            /* continuous contacts follow speed and force changes with this time constant */
    uint32_t seed;
} ms_contact_haptics_config;

void ms_contact_haptics_config_default(ms_contact_haptics_config* config);

/* config may be null for the default. The table starts with one built-in "generic" row. */
ms_status ms_contact_haptics_create(float sample_rate, const ms_contact_haptics_config* config, ms_contact_haptics** haptics);
void ms_contact_haptics_destroy(ms_contact_haptics* haptics);

/* ---- Table (owner thread, not during render) ------------------------------------------------------------------------- */
/* Adds or replaces a row. key: a class name, "classA__classB", or "generic"; [a-z0-9_]+, at most 47 characters. */
ms_status ms_contact_haptics_set_row(ms_contact_haptics* haptics, const char* key, const ms_contact_pair_params* params);
/* Parses rows from text: one row per line, `key field=value field=value ...`, `#` starts a comment. Field names are the
   ms_contact_pair_params member names. A row starts from the generic row as it stands when the line is read (so put
   `generic` first to change the base). refused, when not null, receives the count of lines or fields refused (an unknown
   field, a bad value, a full table); the rest still load. MS_ERR_BAD_FILE when no row loads from non-empty text. */
ms_status ms_contact_haptics_load_table(ms_contact_haptics* haptics, const char* text, size_t length, uint32_t* refused);
uint32_t ms_contact_haptics_row_count(const ms_contact_haptics* haptics);

typedef enum ms_contact_fallback {
    MS_CONTACT_EXACT = 0,          /* "a__b" */
    MS_CONTACT_SWAPPED = 1,        /* "b__a" */
    MS_CONTACT_SOFTER_GENERIC = 2, /* "<softer>__generic" */
    MS_CONTACT_SOFTER_ALONE = 3,   /* "<softer>" */
    MS_CONTACT_HARDER_ALONE = 4,   /* "<harder>" */
    MS_CONTACT_GENERIC = 5,        /* "generic" */
    MS_CONTACT_FALLBACK_COUNT = 6
} ms_contact_fallback;
/* Resolves a pair to a row index (always valid: generic is the last resort), counting the fallback taken. Null names read
   as "generic". Resolve once per pair and keep the index; rows keep their index until destroy. */
int32_t ms_contact_haptics_resolve(ms_contact_haptics* haptics, const char* class_a, const char* class_b, ms_contact_fallback* taken);
/* How often each fallback was taken since creation or ms_contact_haptics_reset_counts. counts has MS_CONTACT_FALLBACK_COUNT. */
void ms_contact_haptics_fallback_counts(const ms_contact_haptics* haptics, uint64_t* counts);
void ms_contact_haptics_reset_counts(ms_contact_haptics* haptics);
ms_status ms_contact_haptics_get_row(const ms_contact_haptics* haptics, int32_t row, ms_contact_pair_params* params, char* key,
                                     size_t key_capacity);

/* ---- Names ----------------------------------------------------------------------------------------------------------- */
/* Named ms_contact_haptics_kind: marathon_spatial_physics.h owns ms_contact_kind (slide, roll, source), and a host includes both. */
typedef enum ms_contact_haptics_kind {
    MS_CONTACT_HAPTICS_IMPACT = 0, MS_CONTACT_HAPTICS_SCRAPE = 1, MS_CONTACT_HAPTICS_ROLL = 2, MS_CONTACT_HAPTICS_SETTLE = 3,
    MS_CONTACT_HAPTICS_RATTLE = 4
} ms_contact_haptics_kind;
typedef enum ms_contact_weight { MS_CONTACT_LIGHT = 0, MS_CONTACT_MEDIUM = 1, MS_CONTACT_HEAVY = 2 } ms_contact_weight;
/* light below half the row's reference impulse, heavy from twice it. */
ms_contact_weight ms_contact_haptics_weight(const ms_contact_haptics* haptics, int32_t row, float impulse_ns);
/* contact.<kind>.<a>__<b>.<weight>, with a and b in the order given (the host puts them in its canonical order). Writes at
   most capacity bytes including the terminator; returns the length it needed, 0 on a bad argument. */
size_t ms_contact_haptics_bank_name(ms_contact_haptics_kind kind, const char* class_a, const char* class_b, ms_contact_weight weight, char* out,
                                    size_t capacity);

/* ---- Equal felt intensity -------------------------------------------------------------------------------------------- */
/* The embedded vibrotactile detection threshold, glabrous skin of the hand, large contactor, as peak displacement in dB
   relative to its value at 250 Hz, interpolated linearly in log frequency and held flat outside 10 Hz to 1 kHz.
   Shape from Verrillo's thenar-eminence measurements (Verrillo 1963, J. Acoust. Soc. Am. 35:1962; 1966; summarised in
   Verrillo 1977, Bull. Psychon. Soc. 9:197): U-shaped with the most sensitive point near 250 Hz, falling about 12 dB per
   doubling of frequency up to it for large contactors (the Pacinian channel), with a break near 40 Hz below which the
   non-Pacinian channel holds the threshold nearly flat. 40 to 250 Hz follows the published slope; the rows below 40 Hz
   and above 250 Hz are estimates of the curve's shape, not read from a table (docs list them as a debt to verify). */
float ms_contact_haptics_threshold_db(float hz);
/* The drive gain that puts a component at hz as far above threshold as the same strength at 250 Hz, in this instance's
   domain, weighting and boost limit. 1 at 250 Hz. */
float ms_contact_haptics_equal_felt_gain(const ms_contact_haptics* haptics, float hz);

/* ---- Events (render thread) ------------------------------------------------------------------------------------------ */
typedef struct ms_contact_impact {
    int32_t row;                   /* from ms_contact_haptics_resolve */
    float impulse_ns;              /* normal impulse, >= 0 */
    float contact_seconds;         /* Hertz contact time; 0: unknown (the row's transient_hz and transient_ms are used) */
    float pan;                     /* -1 left hand .. 1 right hand */
    float gain;                    /* extra scale, >= 0 (distance, priority); 1 */
    uint32_t frame_offset;         /* frames into the next render call */
    uint32_t mode_count;           /* <= MS_CONTACT_HAPTICS_MAX_MODES; the struck body's modes, any order */
    float mode_hz[MS_CONTACT_HAPTICS_MAX_MODES];
    float mode_amplitude[MS_CONTACT_HAPTICS_MAX_MODES]; /* relative, the strongest 1 */
    float mode_decay_seconds[MS_CONTACT_HAPTICS_MAX_MODES]; /* 1 / (damping ratio x angular frequency) */
} ms_contact_impact;
ms_status ms_contact_haptics_impact(ms_contact_haptics* haptics, const ms_contact_impact* impact);

typedef struct ms_contact_continuous {
    int32_t row;
    float normal_force_n;          /* >= 0 */
    float slip_speed;              /* m/s tangential sliding: scrape */
    float rolling_speed;           /* m/s of the contact point carried by spin: roll */
    float radius_m;                /* rolling radius; 0: no once-per-turn component */
    float pan, gain;
} ms_contact_continuous;
/* Starts or updates the continuous contact `id` (any nonzero key the host keeps, such as an episode id). A contact can scrape
   and roll at once. MS_ERR_LIMIT_REACHED when every slot holds a louder contact. */
ms_status ms_contact_haptics_contact(ms_contact_haptics* haptics, uint64_t id, const ms_contact_continuous* contact);
/* Fades the contact out over smoothing_ms. Unknown ids are ignored. */
void ms_contact_haptics_end_contact(ms_contact_haptics* haptics, uint64_t id);

/* Renders frames into left and right (each frames samples, not overlapping), replacing their contents. */
ms_status ms_contact_haptics_render(ms_contact_haptics* haptics, uint32_t frames, float* left, float* right);
/* True while anything still sounds or is queued (an impact ringing, a contact live or fading). */
int ms_contact_haptics_active(const ms_contact_haptics* haptics);
/* Silences every voice and contact; the table and counts stay. */
void ms_contact_haptics_reset(ms_contact_haptics* haptics);

typedef struct ms_contact_haptics_meter {
    float peak_left, peak_right;   /* over the last render */
    uint32_t impact_voices, contacts;
    uint64_t impacts, impacts_replaced, contacts_refused, modes_dropped; /* modes above band_top_hz */
} ms_contact_haptics_meter;
void ms_contact_haptics_get_meter(const ms_contact_haptics* haptics, ms_contact_haptics_meter* meter);

#ifdef __cplusplus
}
#endif

#endif
