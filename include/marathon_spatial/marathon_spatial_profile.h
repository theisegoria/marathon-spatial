/* SPDX-License-Identifier: Apache-2.0 */
#ifndef MARATHON_SPATIAL_PROFILE_H
#define MARATHON_SPATIAL_PROFILE_H
#include "marathon_spatial_bass.h"
#include "marathon_spatial_dynamics.h"
#include "marathon_spatial_loudness.h"
#include "marathon_spatial_room.h"
#include "marathon_spatial_virtualizer.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Profiles describe the physical destination, independently of the number of engine channels.
   An external subwoofer connected to stereo speakers is still a two-channel destination. */
typedef enum ms_output_profile_kind {
    MS_PROFILE_LEGACY = 0, MS_PROFILE_HEADPHONES, MS_PROFILE_BUILT_IN,
    MS_PROFILE_DESK_STEREO, MS_PROFILE_EXTERNAL_SUB, MS_PROFILE_DISCRETE_2_1
} ms_output_profile_kind;

typedef struct ms_output_profile {
    ms_output_profile_kind kind;
    ms_crosstalk_params crosstalk;
    ms_virtual_bass_params virtual_bass;
    ms_bass_management crossover;
    ms_dynamics_params dynamics;
    const char* assumption; /* Static, for display. */
} ms_output_profile;

/* Query, optionally edit, then apply on the control thread and commit. Spatial cancellation
   and virtual bass start off until selected by the listener. A discrete sub needs render_2_1. */
ms_status ms_output_profile_init(ms_output_profile_kind kind, ms_output_profile* profile);
ms_status ms_engine_apply_output_profile(ms_engine* engine, const ms_output_profile* profile);
/* Select a destination without replacing the host's chosen settings. Incompatible processing
   is bypassed at commit. Legacy mode keeps the original two-channel routing behaviour. */
ms_status ms_engine_set_output_target(ms_engine* engine, ms_output_profile_kind target);
/* Engine-owned stages. Pass NULL to disable. The virtualizer accepts a single non-master,
   plain stereo bus. Never feed it an already spatialized master. */
ms_status ms_engine_set_virtualizer(ms_engine* engine, ms_bus stereo_bus, const ms_virtualizer_params* params);
ms_status ms_engine_set_loudness_comp(ms_engine* engine, const ms_loudness_comp_params* params);
ms_status ms_engine_set_room_floor(ms_engine* engine, const ms_room_floor_params* params);
ms_status ms_engine_set_room_coherence(ms_engine* engine, const float* coherence);
#ifdef __cplusplus
}
#endif
#endif
