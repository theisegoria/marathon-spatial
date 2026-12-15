// SPDX-License-Identifier: Apache-2.0
#include "marathon_spatial/marathon_spatial_profile.h"
#include "marathon_spatial/marathon_spatial_eq.h"
#include "core/RtProbe.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <vector>

static void signal(void*, float* l, float* r, uint32_t n, uint64_t start) {
    for (uint32_t i = 0; i < n; ++i) {
        l[i] = .1f * std::sin(.005 * (i + start));
        r[i] = .5f * l[i];
    }
}
static std::vector<float> render(ms_output_profile_kind kind, unsigned chunk, bool effects, ms_hrtf* head) {
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    ms_engine* e = nullptr;
    assert(ms_engine_create(&d, &e) == MS_OK);
    assert(ms_engine_set_hrtf(e, head) == MS_OK);
    ms_output_profile profile{};
    assert(ms_output_profile_init(kind, &profile) == MS_OK && profile.assumption);
    assert(!profile.crosstalk.enabled && !profile.virtual_bass.amount && !profile.dynamics.normalise);
    assert(ms_engine_apply_output_profile(e, &profile) == MS_OK);
    ms_bus stereo{};
    assert(ms_bus_create(e, MS_BUS_MASTER, &stereo) == MS_OK);
    assert(ms_bus_set_processor(e, stereo, signal, nullptr) == MS_OK);
    ms_virtualizer_params v;
    ms_virtualizer_params_default(&v);
    ms_output_eq eq{};
    ms_room_floor_params floor;
    ms_room_floor_params_default(&floor);
    if (kind == MS_PROFILE_HEADPHONES) {
        assert(ms_engine_set_virtual_bass(e, &profile.virtual_bass) == MS_ERR_UNSUPPORTED);
        assert(ms_engine_set_virtualizer(e, MS_BUS_MASTER, &v) == MS_ERR_INVALID_ARGUMENT);
        if (effects) {
            assert(ms_engine_set_virtualizer(e, stereo, &v) == MS_OK);
            assert(ms_engine_set_room_floor(e, &floor) == MS_OK);
        }
    } else {
        assert(ms_engine_set_virtualizer(e, stereo, &v) == MS_ERR_UNSUPPORTED);
        assert(ms_engine_set_room_floor(e, &floor) == MS_ERR_UNSUPPORTED);
        assert(ms_engine_set_output_eq(e, &eq) == MS_ERR_UNSUPPORTED);
    }
    if (kind != MS_PROFILE_DISCRETE_2_1) {
        ms_bass_management split{80,0};
        assert(ms_engine_set_bass_management(e, &split) == MS_ERR_UNSUPPORTED);
    }
    if (effects) {
        ms_loudness_comp_params p;
        ms_loudness_comp_params_default(&p);
        p.listening_phon = 55;
        assert(ms_engine_set_loudness_comp(e, &p) == MS_OK);
    }
    assert(ms_engine_commit(e) == MS_OK);
    constexpr unsigned n = 12288;
    std::vector<float> result(3*n);
    rt_probe_reset();
    rt_probe_watch_this_thread();
    for (unsigned i = 0; i < n; i += chunk)
        ms_engine_render_2_1(e, &result[i], &result[n+i], &result[2*n+i], std::min(chunk, n-i));
    rt_probe_stop();
    assert(rt_probe_count() == 0);
    assert(std::all_of(result.begin(), result.end(), [](float x){return std::isfinite(x);}));
    const auto nonzero = [](float x){return std::fabs(x) > .0001f;};
    assert(std::any_of(result.begin(), result.begin()+n, nonzero));
    assert(std::any_of(result.begin()+2*n, result.end(), nonzero) == (kind == MS_PROFILE_DISCRETE_2_1));
    ms_engine_destroy(e);
    return result;
}
int main() {
    // Vary only the render chunking. Separate sphere cooks can differ by rounding.
    ms_hrtf* head{};
    assert(ms_hrtf_create_sphere(.0875f, 48000, &head) == MS_OK);
    for (auto profile : {MS_PROFILE_HEADPHONES, MS_PROFILE_BUILT_IN, MS_PROFILE_DESK_STEREO,
                         MS_PROFILE_EXTERNAL_SUB, MS_PROFILE_DISCRETE_2_1}) {
        const auto enabled = render(profile, 511, true, head);
        assert(enabled == render(profile, 128, true, head));
        assert(enabled != render(profile, 128, false, head));
    }
    ms_hrtf_release(head);
    std::puts("Five profiles, stage guards, 2.1 mapping, effects, real-time safety and chunk invariance passed.");
}
