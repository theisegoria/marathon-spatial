// SPDX-License-Identifier: Apache-2.0
// Offline, deterministic effects only. Never opens an output device.
#include "marathon_spatial/marathon_spatial.h"
#include "marathon_spatial/marathon_spatial_acoustics.h"
#include "marathon_spatial/marathon_spatial_bass.h"
#include "marathon_spatial/marathon_spatial_dynamics.h"
#include "marathon_spatial/marathon_spatial_eq.h"
#include "marathon_spatial/marathon_spatial_eval.h"
#include "marathon_spatial/marathon_spatial_loudness.h"
#include "marathon_spatial/marathon_spatial_room.h"
#include "marathon_spatial/marathon_spatial_virtualizer.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
using namespace std;
constexpr unsigned rate = 48000, frames = rate * 6, block = 256;
struct Stereo {
    vector<float> l = vector<float>(frames), r = vector<float>(frames);
};
void ok(ms_status s) {
    if (s != MS_OK) throw runtime_error(ms_status_string(s));
}
vector<float> effect() {
    vector<float> x(frames);
    uint32_t seed = 1701;
    float low = 0;
    for (unsigned i = 0; i < frames; i++) {
        seed = 1664525u * seed + 1013904223u;
        float n = float(seed >> 8) / 8388608.f - 1;
        low += .025f * (n - low);
        float t = float(i) / rate, phase = fmod(t, .83f);
        float env = exp(-phase * 17) * (t < 4.5f ? 1.f : 0.f);
        // Irregular mechanical impacts, low rumble and escaping-air noise; no
        // melody.
        x[i] = (.30f * n + .8f * low + .32f * sin(2 * 3.14159265f * 53 * t)) * env * (i / rate % 2 ? .25f : 1.f);
    }
    return x;
}
Stereo render(int row, bool on, ms_hrtf *h) {
    ms_engine_desc d;
    ms_engine_desc_default(&d);
    d.limiter = 0;
    if (row == 1) {
        d.max_hrtf_voices = 0;
        d.binaural_decoder = on ? MS_BINAURAL_DECODER_MAGLS : MS_BINAURAL_DECODER_LEAST_SQUARES;
    }
    ms_engine *e = nullptr;
    ok(ms_engine_create(&d, &e));
    ok(ms_engine_set_hrtf(e, h));
    if (row == 2 && on) {
        ms_crosstalk_params p;
        ms_crosstalk_params_default(&p);
        ok(ms_engine_set_crosstalk(e, &p));
    }
    if (row == 7 && on) {
        ms_output_eq eq{};
        eq.count = 1;
        eq.filters[0] = {MS_EQ_PEAK, 3000, -5, 1};
        ok(ms_engine_set_output_eq(e, &eq));
    }
    auto x = effect();
    ms_buffer b;
    ok(ms_buffer_create(e, x.data(), frames, 1, rate, &b));
    ms_source s;
    ok(ms_source_create(e, &s));
    ms_source_params p;
    ms_source_params_default(&p);
    p.position = {1, 0, -1};
    p.distance_model = MS_DISTANCE_NONE;
    if (row == 12) {
        p.air_absorption = 0;
        p.near_field = 0;
    }
    p.extent_degrees = row == 0 && on ? 90 : 0;
    ok(ms_source_set_params(e, s, &p));
    ok(ms_source_set_buffer(e, s, b, 0, 0));
    ok(ms_source_play(e, s, 0));
    ok(ms_engine_commit(e));
    Stereo out;
    ms_engine_render(e, out.l.data(), out.r.data(), frames);
    ms_engine_destroy(e);
    ms_virtual_bass *bass = nullptr;
    ms_dynamics *dyn = nullptr;
    ms_loudness_comp *loud = nullptr;
    ms_virtualizer *virt = nullptr;
    ms_room_floor *room = nullptr;
    ms_acoustics *acoust = nullptr;
    if (row == 3 && on) {
        ms_virtual_bass_params v;
        ok(ms_virtual_bass_params_preset(MS_VIRTUAL_BASS_DESKTOP, &v));
        ok(ms_virtual_bass_create(rate, &v, &bass));
    }
    if (row == 4 && on) {
        ok(ms_dynamics_create(rate, 2, &dyn));
        ms_dynamics_params v;
        ok(ms_dynamics_params_preset(MS_DYNAMICS_NIGHT, &v));
        ok(ms_dynamics_set_params(dyn, &v));
    }
    if (row == 5 && on) {
        ms_loudness_comp_desc v{rate, 2};
        ok(ms_loudness_comp_create(&v, &loud));
        ms_loudness_comp_params p;
        ms_loudness_comp_params_default(&p);
        p.listening_phon = 53;
        ok(ms_loudness_comp_set_params(loud, &p));
    }
    if (row == 6) {
        for (unsigned i = 0; i < frames; i++) {
            out.l[i] = x[i];
            out.r[i] = i > 2400 ? .7f * x[i - 2400] : 0;
        }
        if (on) {
            ms_virtualizer_desc v;
            ms_virtualizer_desc_default(&v);
            v.hrtf = h;
            ok(ms_virtualizer_create(&v, &virt));
        }
    }
    if (row == 8 && on) {
        ms_room_floor_params v;
        ms_room_floor_params_default(&v);
        ok(ms_room_floor_create(rate, &v, &room));
    }
    if (row == 10) {
        ms_acoustics_config c;
        ms_acoustics_config_default(&c);
        c.convolution_seconds = 0;
        c.energy_paths = 0;
        acoust = ms_acoustics_create(&c);
        if (!acoust) throw runtime_error("acoustics create failed");
        ms_acoustic_box box{{-3, -2, -3}, {3, 2, 3}};
        ms_acoustic_room r{};
        r.bounds = &box;
        r.bound_count = 1;
        r.volume = 144;
        r.surface_area = 168;
        for (float &a : r.absorption_area) a = 35;
        ms_acoustics_room_add(acoust, &r);
        ms_acoustics_tick(acoust, .016f);
        ok(ms_acoustics_reverb_prepare(acoust));
        if (on) {
            float coherence[MS_LATE_COHERENCE_BANDS];
            ok(ms_hrtf_diffuse_coherence(h, ms_late_coherence_hz, MS_LATE_COHERENCE_BANDS, coherence));
            ms_acoustics_set_late_coherence(acoust, coherence);
        }
    }
    for (unsigned i = 0; i < frames; i += block) {
        unsigned n = min(block, frames - i);
        float *io[] = {out.l.data() + i, out.r.data() + i};
        if (bass) ok(ms_virtual_bass_process(bass, io[0], io[1], n));
        if (dyn) ok(ms_dynamics_process(dyn, io, 2, n));
        if (loud) ok(ms_loudness_comp_process(loud, io, n));
        if (virt) ok(ms_virtualizer_process(virt, io, n));
        if (room) ms_room_floor_process(room, io[0], io[1], n, i);
        if (acoust) {
            const float *input[] = {x.data() + i};
            float *l[] = {io[0]};
            float *r[] = {io[1]};
            ms_acoustics_reverb_process(acoust, input, l, r, n);
        }
    }
    if (bass) ms_virtual_bass_destroy(bass);
    if (dyn) ms_dynamics_destroy(dyn);
    if (loud) ms_loudness_comp_destroy(loud);
    if (virt) ms_virtualizer_release(virt);
    if (room) ms_room_floor_destroy(room);
    if (acoust) ms_acoustics_destroy(acoust);
    return out;
}
float loudness(Stereo s) {
    ms_dynamics *d = nullptr;
    ok(ms_dynamics_create(rate, 2, &d));
    for (unsigned i = 0; i < frames; i += block) {
        float *io[] = {s.l.data() + i, s.r.data() + i};
        ok(ms_dynamics_process(d, io, 2, min(block, frames - i)));
    }
    ms_loudness l{};
    ok(ms_dynamics_get_loudness(d, &l));
    ms_dynamics_destroy(d);
    if (!isfinite(l.integrated_lufs)) throw runtime_error("silent/nonfinite render");
    return l.integrated_lufs;
}
void gain(Stereo &s, float g) {
    for (auto *v : {&s.l, &s.r})
        for (float &x : *v) x *= g;
}
float peak(const Stereo &s) {
    float p = 0;
    for (auto *v : {&s.l, &s.r})
        for (float x : *v) {
            if (!isfinite(x)) throw runtime_error("nonfinite sample");
            p = max(p, abs(x));
        }
    return p;
}
void wav(const filesystem::path &path, const Stereo &s) {
    ofstream f(path, ios::binary);
    auto u16 = [&](uint16_t x) {
        for (int j = 0; j < 2; j++) f.put(char(x >> (8 * j)));
    };
    auto u32 = [&](uint32_t x) {
        for (int j = 0; j < 4; j++) f.put(char(x >> (8 * j)));
    };
    f.write("RIFF", 4);
    u32(36 + frames * 4);
    f.write("WAVEfmt ", 8);
    u32(16);
    u16(1);
    u16(2);
    u32(rate);
    u32(rate * 4);
    u16(4);
    u16(16);
    f.write("data", 4);
    u32(frames * 4);
    for (unsigned i = 0; i < frames; i++) {
        u16(uint16_t(int16_t(lround(s.l[i] * 32767))));
        u16(uint16_t(int16_t(lround(s.r[i] * 32767))));
    }
    f.close();
    if (!f) throw runtime_error("write failed");
}
// A common dry scene for offline adapters. Exchange floats before any level matching or quantisation.
static_assert(endian::native == endian::little && sizeof(float) == 4);
void writeFloats(const filesystem::path &path, const vector<float> &samples) {
    ofstream f(path, ios::binary);
    f.exceptions(ios::badbit | ios::failbit);
    f.write(reinterpret_cast<const char *>(samples.data()), samples.size() * sizeof(float));
    f.close();
}
void exportScene(const filesystem::path &dir, const Stereo &native) {
    writeFloats(dir / "source-mono.f32", effect());
    vector<float> interleaved(2 * frames);
    for (unsigned i = 0; i < frames; ++i) {
        interleaved[2 * i] = native.l[i];
        interleaved[2 * i + 1] = native.r[i];
    }
    writeFloats(dir / "native-stereo.f32", interleaved);
    ofstream f(dir / "scene.json");
    f.exceptions(ios::badbit | ios::failbit);
    f << R"({"schema":1,"id":"dry-right-front-v1","rate":)" << rate << R"(,"frames":)" << frames
      << R"(,"encoding":"float32le","source":"source-mono.f32","native":"native-stereo.f32",)"
      << R"("listenerMetres":[0,0,0],"forward":[0,0,-1],"up":[0,1,0],"sourceMetres":[1,0,-1],)"
      << R"("sphereRadiusMetres":0.0875,"distanceAttenuation":false,"air":false,"nearField":false,)"
      << R"("propagationDelay":false,"room":false,"limiter":false,"output":"interleaved L R"})" << "\n";
    f.close();
}
Stereo importRender(const filesystem::path &path) {
    ifstream f(path, ios::binary);
    vector<float> interleaved(2 * frames);
    if (!f.read(reinterpret_cast<char *>(interleaved.data()), interleaved.size() * sizeof(float)) || f.peek() != EOF)
        throw runtime_error("Expected exactly six seconds of interleaved stereo float32le at 48 kHz");
    Stereo s;
    for (unsigned i = 0; i < frames; ++i) {
        s.l[i] = interleaved[2 * i];
        s.r[i] = interleaved[2 * i + 1];
    }
    float p = peak(s);
    if (p == 0 || p >= 1) throw runtime_error("Comparison is silent or reaches full scale");
    return s;
}

const char *ids[] = {"extent",      "magls",        "crosstalk",  "virtual-bass", "dynamics",  "equal-loudness",
                     "virtualizer", "headphone-eq", "room-floor", "head-width",   "late-field"};
const char *cues[] = {"Does the impact occupy a wider area while its centre stays right-front?",
                      "Compare high-frequency clarity on the shared ambisonic voice; listen for "
                      "colouration.",
                      "Desk speakers only: sit at the centre of the assumed stereo triangle; "
                      "compare image separation and tone.",
                      "Small speakers: compare the impression of low impact weight and listen "
                      "for buzzy harmonics. Repeat with your subwoofer separately.",
                      "Compare quiet impacts against strong impacts; listen for pumping and "
                      "softened attacks.",
                      "At a comfortable quiet volume compare low-end balance; phon is a nominal "
                      "setting, not calibrated SPL.",
                      "Headphones: compare inside-head stereo against two virtual speakers in "
                      "front.",
                      "Illustrative 3 kHz cut only, not a correction for your model; compare "
                      "tone without assuming improvement.",
                      "Compare dry impacts against a subtle short room tail; listen for "
                      "externalisation and unwanted haze.",
                      "Compare original head size against 0.16 m fitted width; judge angle "
                      "consistency, not loudness.",
                      "Listen to the late tail around the head; compare uncorrelated ears "
                      "against HRTF diffuse coherence."};
int main(int argc, char **argv) {
    try {
        if (argc != 2 && argc != 4) {
            cerr << "Usage: ms_listening_pack OUTPUT [SELECTED.mshrtf "
                    "BASELINE.mshrtf | --compare OTHER-STEREO.f32]\n";
            return 2;
        }
        const bool compare = argc == 4 && string(argv[2]) == "--compare";
        Stereo other;
        if (compare) other = importRender(argv[3]);
        filesystem::path dir = argv[1];
        if (!filesystem::create_directories(dir)) throw runtime_error("output must be a new directory");
        ms_hrtf *h = nullptr;
        ok(ms_hrtf_create_sphere(.0875f, rate, &h));
        auto native = render(12, false, h);
        exportScene(dir, native);
        ofstream manifest(dir / "manifest.json");
        ofstream metrics(dir / "metrics.json");
        manifest.exceptions(ios::badbit | ios::failbit);
        metrics.exceptions(ios::badbit | ios::failbit);
        manifest << "{\"schema\":1,\"libraryVersion\":\"" << ms_version_string() << "\",\"pairs\":[";
        metrics << "[";
        for (int row = 0; row < (argc == 4 ? 12 : 11); row++) {
            const bool external = row == 11 && compare;
            string id = row < 11 ? ids[row] : external ? "renderer-comparison" : "hrtf-preference";
            ms_hrtf *fitted = nullptr;
            ms_hrtf *baseline = nullptr;
            if (row == 9) ok(ms_hrtf_fit_head(h, .16f, &fitted));
            if (row == 11 && !external) {
                ok(ms_hrtf_load(argv[2], rate, &fitted));
                ok(ms_hrtf_load(argv[3], rate, &baseline));
            }
            auto a = external ? native : render(row, false, baseline ? baseline : h);
            auto b = external ? other : render(row, true, fitted ? fitted : h);
            if (fitted) ms_hrtf_release(fitted);
            if (baseline) ms_hrtf_release(baseline);
            gain(a, pow(10.f, (-25 - loudness(a)) / 20));
            gain(b, pow(10.f, (-25 - loudness(b)) / 20));
            float common = min(1.f, .85f / max(peak(a), peak(b)));
            gain(a, common);
            gain(b, common);
            float la = loudness(a), lb = loudness(b);
            for (int attempt = 0; attempt < 8 && abs(la - lb) > .10f; attempt++) {
                float target = min(la, lb);
                gain(a, pow(10.f, (target - la) / 20));
                gain(b, pow(10.f, (target - lb) / 20));
                la = loudness(a);
                lb = loudness(b);
            }
            if (abs(la - lb) > .15f) throw runtime_error(id + ": loudness match exceeds 0.15 LU: " + to_string(la) + " / " + to_string(lb));
            wav(dir / (id + "-off.wav"), a);
            wav(dir / (id + "-on.wav"), b);
            manifest << (row ? "," : "") << "{\"id\":\"" << id << "\",\"cue\":\""
                     << (row < 11 ? cues[row]
                                  : external ? "Compare the right-front image and tone. Record your verdict before revealing the renderer."
                                  : "Blind follow-up: compare your selected HRTF "
                                    "against the baseline on identical held-out "
                                    "impacts. Record before revealing.")
                     << "\",\"off\":\"" << id << "-off.wav\",\"on\":\"" << id << "-on.wav\",\"offLUFS\":" << la << ",\"onLUFS\":" << lb
                     << "}";
            metrics << (row ? "," : "") << "{\"id\":\"" << id << "\",\"conditions\":[";
            for (int k = 0; k < 2; k++) {
                auto &s = k ? b : a;
                float iacc, lag;
                ok(ms_eval_iacc(s.l.data(), s.r.data(), frames, rate, .001, &iacc, &lag));
                float hz[32], co[32];
                unsigned n = ms_eval_third_octaves(100, 8000, hz, 32);
                ok(ms_eval_coherence(s.l.data(), s.r.data(), frames, rate, hz, n, 1.f / 3, co));
                metrics << (k ? "," : "") << "{\"iacc\":" << iacc << ",\"lagSeconds\":" << lag << ",\"peak\":" << peak(s)
                        << ",\"coherence\":[";
                for (unsigned j = 0; j < n; j++) metrics << (j ? "," : "") << "[" << hz[j] << "," << co[j] << "]";
                metrics << "]}";
            }
            metrics << "]}";
        }
        manifest << "]}\n";
        metrics << "]\n";
        manifest.close();
        metrics.close();
        ms_hrtf_release(h);
        cout << "Offline pack written. No listening verdict implied.\n";
    } catch (const exception &e) {
        cerr << e.what() << "\n";
        return 1;
    }
}
