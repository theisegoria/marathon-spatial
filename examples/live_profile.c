/* SPDX-License-Identifier: Apache-2.0
 * Each example uses the same source and engine. Only the destination changes.
 * No output device is queried or opened without --play.
 */
#include "marathon_spatial/marathon_spatial_output.h"
#include "marathon_spatial/marathon_spatial_profile.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define TRY(call) do { status = (call); if (status != MS_OK) { \
    fprintf(stderr, "%s failed (%s)\n", #call, ms_status_string(status)); goto finish; } } while (0)

int main(int argc, char** argv) {
    ms_engine* engine = NULL;
    ms_output* output = NULL;
    ms_status status = MS_OK;
    ms_output_profile profile;
    TRY(ms_output_profile_init(EXAMPLE_PROFILE, &profile));
    puts(profile.assumption);
    if (argc != 2 || strcmp(argv[1], "--play") != 0) {
        puts("Supply --play to hear six seconds of soft moving noise on the default output.");
        return argc == 1 ? 0 : 2;
    }
    if (profile.kind == MS_PROFILE_DISCRETE_2_1) {
        int32_t sub = -1;
        TRY(ms_output_device_sub_channel(NULL, &sub));
        if (sub < 0) {
            fputs("This route has no independent sub channel. Use stereo for speakers with a sub out.\n", stderr);
            return 1;
        }
    }
    if (profile.kind == MS_PROFILE_DESK_STEREO) profile.crosstalk.enabled = 1;
    ms_engine_desc desc;
    ms_engine_desc_default(&desc);
    desc.limiter = 1;
    TRY(ms_engine_create(&desc, &engine));
    TRY(ms_engine_apply_output_profile(engine, &profile));
    float noise[48000];
    uint32_t seed = 19;
    for (unsigned i = 0; i < 48000; ++i) {
        seed = 1664525u * seed + 1013904223u;
        noise[i] = .025f * (float)((int32_t)(seed >> 8) - 8388608) / 8388608.f;
    }
    ms_buffer buffer;
    ms_source source;
    TRY(ms_buffer_create(engine, noise, 48000, 1, 48000, &buffer));
    TRY(ms_source_create(engine, &source));
    TRY(ms_source_set_buffer(engine, source, buffer, 0, 1));
    TRY(ms_source_set_pose(engine, source, (ms_vec3){0,0,-1}, (ms_vec3){0}));
    TRY(ms_source_play(engine, source, 0));
    TRY(ms_engine_commit(engine));
    ms_output_config config;
    ms_output_config_init(&config);
    TRY(ms_output_create_configured(engine, &config, &output));
    TRY(ms_output_start(output));
    for (unsigned step = 0; step < 120; ++step) {
        if (step % 5 == 0) {
            status = ms_output_service(output);
            ms_output_route_info info;
            ms_output_get_route_info(output, &info);
            if (!step || info.events || !info.available)
                printf("%s  %.0f Hz, %.1f ms\n", info.reason, info.device.sample_rate, info.total_latency_seconds * 1000);
            if (status != MS_OK) { usleep(50000); continue; }
            if (profile.kind == MS_PROFILE_DISCRETE_2_1 && info.device.classification != MS_DEVICE_TRUE_2_1) {
                status = MS_ERR_UNSUPPORTED;
                break;
            }
        }
        const float x = sinf((float)step * .05235988f);
        TRY(ms_source_set_pose(engine, source, (ms_vec3){x, 0, -1}, (ms_vec3){0}));
        TRY(ms_engine_commit(engine));
        usleep(50000);
    }
finish:
    ms_output_destroy(output);
    ms_engine_destroy(engine);
    return status == MS_OK ? 0 : 1;
}
