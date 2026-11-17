/* SPDX-License-Identifier: Apache-2.0
 *
 * HRTF catalogue: choosing a listener's head from hundreds without loading hundreds.
 *
 * A borrowed head is the main reason binaural sound is heard behind, inside the head or at the wrong height. The best a host can do
 * without measuring the listener is to pick the closest head from a large measured database (SONICOM, HUTUBS, ARI, ...). The full
 * filters of such a database take gigabytes; a catalogue holds only a small description of each head, about 300 bytes:
 *
 *   - its interaural time differences across the right half of the horizontal plane (0 to 180 degrees, 15 degree steps),
 *   - its interaural level differences at the same angles, 2 to 10 kHz,
 *   - the frequency of the first pinna notch in the median plane ahead, at -30, 0 and +30 degrees elevation (5 to 12 kHz),
 *   - the head width its delays imply, and any measured anthropometry the database provides.
 *
 * With it a host ranks heads by how close their anthropometry is to the listener's, picks a varied shortlist, and loads only the
 * heads a listening test is playing. tools/hrtf_catalogue.cpp builds a catalogue from SOFA files or cooked .mshrtf packs.
 *
 * All functions are control side. Catalogues are not thread safe: one thread at a time per catalogue.
 */
#ifndef MARATHON_SPATIAL_HRTF_CATALOGUE_H
#define MARATHON_SPATIAL_HRTF_CATALOGUE_H

#include "marathon_spatial.h"

#if defined(__cplusplus)
extern "C" {
#endif

#define MS_HRTF_FEATURE_AZIMUTHS 13u /* 0, 15, ... 180 degrees to the right, horizontal plane. */
#define MS_HRTF_FEATURE_NOTCHES 3u   /* Median plane ahead at -30, 0 and +30 degrees elevation. */

/* Measured head and ear sizes, metres. 0 is unknown. Head width is ear to ear above the ears (CIPIC x1), depth front to back
   (x3), pinna height the ear's length (d5). */
typedef struct ms_hrtf_anthropometry {
    float head_width_m;
    float head_depth_m;
    float pinna_height_m;
} ms_hrtf_anthropometry;

typedef struct ms_hrtf_features {
    float itd_us[MS_HRTF_FEATURE_AZIMUTHS];   /* Left ear's onset minus the right's, microseconds: positive to the right. */
    float ild_db[MS_HRTF_FEATURE_AZIMUTHS];   /* Right ear's level over the left's, 2 to 10 kHz, dB. */
    float notch_hz[MS_HRTF_FEATURE_NOTCHES];  /* The deepest notch at least 3 dB deep between 5 and 12 kHz, both ears averaged; 0 none. */
    float estimated_head_width_m;             /* The width whose spherical head gives the largest ITD (Woodworth), on the scale
                                                 ms_hrtf_fit_head uses: 0.152 m is the 0.0875 m sphere. */
} ms_hrtf_features;

typedef struct ms_hrtf_catalogue_entry {
    char id[64];       /* How the host finds the head again: a pack's file name, a database's subject code. */
    char name[64];
    char licence[64];
    ms_hrtf_features features;
    ms_hrtf_anthropometry anthropometry;
} ms_hrtf_catalogue_entry;

typedef struct ms_hrtf_catalogue ms_hrtf_catalogue;

/* Describes a set. MS_ERR_INVALID_ARGUMENT for a missing pointer. */
ms_status ms_hrtf_compute_features(const ms_hrtf* hrtf, ms_hrtf_features* features);

/* How differently two heads should sound, in units of about one just-noticeable step: an RMS over the ITD curve (40 us a step), the
   ILD curve (2 dB) and the notch frequencies (a sixth of an octave; a notch one head has and the other lacks counts 1.5 steps). */
float ms_hrtf_features_distance(const ms_hrtf_features* a, const ms_hrtf_features* b);

/* How far a head's anthropometry is from the listener's, in population standard deviations (RMS over the sizes both know). A head
   with no measured width uses its estimated width. Negative when they share no size. */
float ms_hrtf_anthropometry_distance(const ms_hrtf_anthropometry* listener, const ms_hrtf_catalogue_entry* entry);

ms_status ms_hrtf_catalogue_create(ms_hrtf_catalogue** catalogue);
void ms_hrtf_catalogue_destroy(ms_hrtf_catalogue* catalogue);
/* Adds or, for an id already present, replaces an entry. MS_ERR_INVALID_ARGUMENT for an empty id. */
ms_status ms_hrtf_catalogue_add(ms_hrtf_catalogue* catalogue, const ms_hrtf_catalogue_entry* entry);
/* Describes the set and adds it under id, with the set's own name and licence. anthropometry may be null. */
ms_status ms_hrtf_catalogue_add_set(ms_hrtf_catalogue* catalogue, const char* id, const ms_hrtf* hrtf, const ms_hrtf_anthropometry* anthropometry);
uint32_t ms_hrtf_catalogue_count(const ms_hrtf_catalogue* catalogue);
/* MS_ERR_NOT_FOUND past the end. */
ms_status ms_hrtf_catalogue_get(const ms_hrtf_catalogue* catalogue, uint32_t index, ms_hrtf_catalogue_entry* entry);
/* The entry's index, or MS_ERR_NOT_FOUND. */
ms_status ms_hrtf_catalogue_find(const ms_hrtf_catalogue* catalogue, const char* id, uint32_t* index);
/* ms_hrtf_features_distance between two entries; negative for an index out of range. */
float ms_hrtf_catalogue_distance(const ms_hrtf_catalogue* catalogue, uint32_t a, uint32_t b);

/* Writes a compact file (.mshcat): a header, then the entries. MS_ERR_BAD_FILE when it cannot write. */
ms_status ms_hrtf_catalogue_save(const ms_hrtf_catalogue* catalogue, const char* path);
/* MS_ERR_NOT_FOUND for a missing file, MS_ERR_BAD_FILE for anything that is not a catalogue of this version. */
ms_status ms_hrtf_catalogue_load(const char* path, ms_hrtf_catalogue** catalogue);

/* Every entry's index, closest anthropometry first; entries sharing no size with the listener come last in catalogue order, as
   do all entries when listener is null. distances (optional) receives each one's ms_hrtf_anthropometry_distance. Writes up to
   capacity and returns how many it wrote. */
uint32_t ms_hrtf_catalogue_rank(const ms_hrtf_catalogue* catalogue, const ms_hrtf_anthropometry* listener, uint32_t* order,
                                float* distances, uint32_t capacity);

/* A listening test's field: the pool entries closest in anthropometry (all of them when pool is 0 or exceeds the count), then from
   those, count heads as unlike each other as possible (farthest-point by ms_hrtf_features_distance, starting from the closest), so
   a short test covers the variety a large database offers. Returns how many indices it wrote, closest first. */
uint32_t ms_hrtf_catalogue_shortlist(const ms_hrtf_catalogue* catalogue, const ms_hrtf_anthropometry* listener, uint32_t pool,
                                     uint32_t count, uint32_t* indices);

#if defined(__cplusplus)
}
#endif

#endif
