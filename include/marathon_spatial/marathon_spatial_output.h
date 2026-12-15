/* SPDX-License-Identifier: Apache-2.0
 *
 * Live output. This is the only part of the library that touches an audio device, and it lives in its own library
 * target so offline users, and every test, link code that cannot open one.
 */
#ifndef MARATHON_SPATIAL_OUTPUT_H
#define MARATHON_SPATIAL_OUTPUT_H

#include "marathon_spatial.h"
#include "marathon_spatial_apple.h"

#if defined(__cplusplus)
extern "C" {
#endif

typedef struct ms_output ms_output;

/* The nominal rate of the default output device, so an engine can be created to match it. */
ms_status ms_output_default_sample_rate(float* sample_rate);

/* Where the speakers of an output device stand, in its channel order, from the layout the device reports (its Audio MIDI Setup speaker
   configuration). Create an engine with this layout and the output plays one engine channel to each device channel. Channels with no
   position (unknown or discrete) come back as lfe and stay silent. device_uid as for ms_output_create. MS_ERR_NOT_FOUND when the device
   reports no layout it can place; a plain stereo device reports L and R. */
ms_status ms_output_device_layout(const char* device_uid, ms_speaker_layout* layout);
/* The device channel a stereo engine's subwoofer feed goes to when the device is 2.1: a channel labelled LFE beside ones labelled left and
   right, or the third of exactly three unlabelled channels. *channel is -1 when there is none. A stereo engine on such a device renders
   with ms_engine_render_2_1, so ms_engine_set_bass_management takes effect there. */
ms_status ms_output_device_sub_channel(const char* device_uid, int32_t* channel);

/* Binds an engine to a device. device_uid is a Core Audio device UID, or NULL for the default output device.
   Fails with MS_ERR_RATE_MISMATCH when the device's rate is not the engine's. Nothing runs until ms_output_start().
   A speaker engine plays engine channel c on device channel c when the device has a channel for each; otherwise, like a headphone engine,
   it plays stereo on the first two (a speaker engine folded down), and a mono device takes the mid signal. */
ms_status ms_output_create(ms_engine* engine, const char* device_uid, ms_output** output);
/* Opt-in robust output. Calls on one serialized control thread; service every 250 ms, also while stopped.
   NULL UID follows the default. Non-NULL UID stays pinned and retries that same device after loss.
   Existing create/stats ABI and strict matching-rate behavior are unchanged. */
typedef enum ms_output_policy { MS_OUTPUT_AUTOMATIC = 0, MS_OUTPUT_FORCE_NATIVE = 1, MS_OUTPUT_FORCE_PHASE = 2 } ms_output_policy;
typedef enum ms_output_transport { MS_TRANSPORT_UNKNOWN = 0, MS_TRANSPORT_BUILT_IN, MS_TRANSPORT_USB,
    MS_TRANSPORT_BLUETOOTH, MS_TRANSPORT_AIRPLAY, MS_TRANSPORT_HDMI, MS_TRANSPORT_OTHER } ms_output_transport;
typedef enum ms_output_device_class { MS_DEVICE_UNKNOWN = 0, MS_DEVICE_BUILT_IN_SPEAKERS,
    MS_DEVICE_HEADPHONES, MS_DEVICE_STEREO, MS_DEVICE_TRUE_2_1, MS_DEVICE_MULTICHANNEL } ms_output_device_class;
typedef struct ms_output_config {
    const char* device_uid;
    ms_output_policy policy;
    uint32_t allow_sample_rate_conversion;
} ms_output_config;
typedef struct ms_output_device_info {
    ms_output_transport transport;
    ms_output_device_class classification;
    uint32_t channels;
    float sample_rate;
    uint32_t degraded_bluetooth; /* Observed mono or <=24 kHz Bluetooth; call-profile suspicion, not codec proof. */
    uint32_t apple_spatial_support_verified; /* Always 0 until a capability API proves support. */
    char reason[192];
} ms_output_device_info;
enum { MS_OUTPUT_EVENT_ROUTE_CHANGED = 1, MS_OUTPUT_EVENT_DEVICE_LOST = 2,
    MS_OUTPUT_EVENT_RATE_CHANGED = 4, MS_OUTPUT_EVENT_BLUETOOTH_DEGRADED = 8,
    MS_OUTPUT_EVENT_RECOVERED = 16, MS_OUTPUT_EVENT_BLUETOOTH_RESTORED = 32 };
typedef struct ms_output_route_info {
    ms_output_device_info device;
    ms_output_policy active_policy; /* Automatic currently selects native; PHASE is gated out. */
    uint32_t available;
    uint32_t events; /* Last service call; not consumed by readback. */
    uint64_t generation;
    float engine_sample_rate;
    uint32_t converting;
    uint32_t device_latency_frames; /* Device-rate units. */
    uint32_t converter_latency_frames; /* Engine-rate units. */
    double total_latency_seconds;
    char reason[192];
} ms_output_route_info;
void ms_output_config_init(ms_output_config* config);
ms_status ms_output_create_configured(ms_engine* engine, const ms_output_config* config, ms_output** output);
ms_status ms_output_service(ms_output* output);
void ms_output_get_route_info(const ms_output* output, ms_output_route_info* info);
ms_status ms_output_classify_device(const char* device_uid, ms_output_device_info* info);

ms_status ms_output_start(ms_output* output);
ms_status ms_output_stop(ms_output* output);
void ms_output_destroy(ms_output* output);

/* Position tracking by the front camera, for steering crosstalk cancellation to where the listener sits. Apple's Vision framework finds
   the box round each person's upper body; the largest is followed, whoever else is in view, and the canceller keeps running. Only the
   position leaves the tracker: it never estimates which way anyone faces, and no image is kept. The first start asks the user for camera
   access, which the host app's Info.plist must explain under NSCameraUsageDescription. */
typedef struct ms_head_tracker ms_head_tracker;

typedef struct ms_head_tracker_config {
    float horizontal_fov_degrees;  /* The camera's horizontal field of view; macOS does not report it. 0 takes 70, about a Mac's built-in camera. */
    float body_width_m;            /* The real width of an upper body. 0 takes 0.42, about the shoulders. */
    float frames_per_second;       /* Frames looked at each second. 0 takes 15. */
    float smoothing;               /* How much of each new reading is taken, 0 to 1. 0 takes 0.35. */
} ms_head_tracker_config;

/* MS_ERR_DEVICE when the Mac has no camera. Nothing runs until ms_head_tracker_start. config may be NULL. */
ms_status ms_head_tracker_create(const ms_head_tracker_config* config, ms_head_tracker** tracker);
/* Starts the camera, asking for access the first time. MS_ERR_UNSUPPORTED when access has been refused. */
ms_status ms_head_tracker_start(ms_head_tracker* tracker);
void ms_head_tracker_stop(ms_head_tracker* tracker);
void ms_head_tracker_destroy(ms_head_tracker* tracker);
/* The latest smoothed position. valid is 0 until someone is seen, and again once no one has been for half a second. Any thread. */
void ms_head_tracker_get(const ms_head_tracker* tracker, ms_head_position* head);
/* As ms_head_tracker_get, with when that position was measured: the camera frame's capture time on the host clock (mach_absolute_time
   ticks) less the lag of the smoothing, for ms_engine_set_crosstalk_at. 0 when the position is invalid or the frame had no time. */
void ms_head_tracker_get_at(const ms_head_tracker* tracker, ms_head_position* head, uint64_t* measured_host_time);
/* Measures once where the listener sits, then turns the camera off, so nothing watches them afterwards: starts the camera, reads
   twenty times a second for `seconds` (0 takes 2, up to 10), stops it, and gives the median (ms_head_position_median). Blocks for
   that long: call it off the main and audio threads. MS_ERR_NOT_FOUND when no one was in view long enough; the camera is stopped
   whatever the result. Store the result as the manual listening position. */
ms_status ms_head_tracker_measure(ms_head_tracker* tracker, float seconds, ms_head_position* head);

/* Puts the stage after a speaker engine's render on this output, which then plays the stage's binaural stereo; NULL removes it. Only
   while the output is stopped (MS_ERR_INVALID_ARGUMENT otherwise, or for a stereo engine). The stage must outlive its use here.
   The stage's max_frames must cover the device's buffer. */
ms_status ms_output_set_apple_spatial(ms_output* output, ms_apple_spatial* stage);

typedef struct ms_output_stats {
    uint64_t callbacks;
    uint64_t overruns;      /* Cycles the HAL reported as overloaded. */
    uint32_t buffer_frames;
    uint32_t workgroup_joined;
    uint32_t device_alive;
    uint32_t latency_frames; /* Device, stream and safety offset latency. */
    uint32_t device_channels;  /* Output channels the device has. */
    uint32_t engine_channels;  /* Channels the engine renders to it: its speakers, 2 when it plays stereo, 3 for 2.1. */
    int32_t sub_channel;       /* The device channel the subwoofer feed goes to (ms_engine_render_2_1), or -1. */
} ms_output_stats;

void ms_output_get_stats(const ms_output* output, ms_output_stats* stats);

#if defined(__cplusplus)
}
#endif
#endif
