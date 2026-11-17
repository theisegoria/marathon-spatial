/*
 * Marathon Spatial: Apple's spatial mixer as a final binaural stage, C API. Part of the core library: it opens no device.
 */
#ifndef MARATHON_SPATIAL_APPLE_H
#define MARATHON_SPATIAL_APPLE_H

#include "marathon_spatial.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Apple's spatial mixer as the last stage on Apple headphones. The engine renders the whole scene, acoustics included, into a speaker
   bed (7.1.4 is the usual choice); Apple's AUSpatialMixer turns that bed into binaural with its own head tracking and, when the app
   carries the com.apple.developer.spatial-audio.profile-access entitlement and the listener made a profile, their personalised HRTF.
   Each bed channel is placed at its speaker's direction, so any layout works. Nothing here opens a device: process pulls the mixer,
   so it runs inside an output callback or offline. Create and destroy on a control thread; process on one render thread. */
typedef struct ms_apple_spatial ms_apple_spatial;
/* MS_ERR_UNSUPPORTED when the system has no spatial mixer. head_tracking nonzero follows the listener's AirPods. */
ms_status ms_apple_spatial_create(float sample_rate, const ms_speaker_layout* bed, uint32_t max_frames, int head_tracking,
                                  ms_apple_spatial** stage);
void ms_apple_spatial_destroy(ms_apple_spatial* stage);
/* channels holds one pointer per bed speaker, frames each; left and right take frames. Real-time safe. */
ms_status ms_apple_spatial_process(ms_apple_spatial* stage, const float* const* channels, uint32_t frames, float* left, float* right);
/* Nonzero once the mixer reports it is using the listener's personalised HRTF. Any thread. */
int ms_apple_spatial_personalized(const ms_apple_spatial* stage);
#ifdef __cplusplus
}
#endif

#endif
