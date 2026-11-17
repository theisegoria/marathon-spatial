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
    float level_db;        /* The tail's level against the dry sound, -40 to 0. Default -18. Below -39 is off. */
    float rt60_seconds;    /* Mid-band decay, 0.1 to 1.5. Default 0.35, a furnished room. */
    float high_damping;    /* How much faster the top decays than the middle, 1 to 4. Default 2. */
    float predelay_ms;     /* Before the tail starts, 0 to 40. Default 8. */
    float low_cut_hz;      /* Nothing below this enters the room, 20 to 400. Default 150. */
} ms_room_floor_params;

void ms_room_floor_params_default(ms_room_floor_params* params);
ms_status ms_room_floor_create(float sample_rate, const ms_room_floor_params* params, ms_room_floor** room);
void ms_room_floor_destroy(ms_room_floor* room);
ms_status ms_room_floor_set_params(ms_room_floor* room, const ms_room_floor_params* params);
/* An ms_bus_processor: user is the ms_room_floor. Adds the tail to left and right in place. frames up to 4096 per call. */
void ms_room_floor_process(void* room, float* left, float* right, uint32_t frames, uint64_t frame);
void ms_room_floor_reset(ms_room_floor* room);

#ifdef __cplusplus
}
#endif

#endif
