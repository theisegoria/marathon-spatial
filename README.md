# Marathon Spatial

Spatial audio and physics-based audio for macOS, on any headphones. Open source under Apache-2.0.

Headphones play a finished binaural signal, so every model gets the same spatial result, shaped only by its own
sound. Bring your own audio, or let the physics of an object make the sound. Use it as a C library, or in Marathon
Spatial Studio, a native macOS 27 app.

> **Status: pre-release.** Interfaces may change. See [feature status](#feature-status) for what has landed.

## What it does

**Spatial audio**

- HRTF rendering with interpolation, plus your own SOFA files
- Near-field, ISO 9613-1 air absorption, Doppler, directivity and per-source filters
- Early reflections traced from live geometry, so moving doors and destruction change the sound
- Diffraction around the edges of live geometry: over a wall's top or round both corners of a pillar, with per-band wedge loss
- Baked probes for static scenes: a converged reverb field the moment a listener arrives, refined by the live field, and routes
  round any number of corners, still checked by live rays
- Hybrid late reverb in the listener's room: an energy field traced from the listener becomes a first-order ambisonic impulse
  response for convolution, and a feedback network carries the tail on at the level the field reached
- Late reverb per room, driven by real room volume and absorption, coupled through portals
- Higher-order ambisonic beds decoded through the same HRTFs
- Crosstalk cancellation for binaural sound on two speakers, such as a laptop's or a desk pair: the image reaches well past the speakers.
  It holds a few centimetres around the listener, and follows where they sit when the front camera tracks them
- Loudspeaker layouts from mono to 7.1.4 or your own: sources pan between speakers (VBAP), and the ambisonic mix with beds and
  reflections decodes to the layout (AllRAD, max-rE)
- Head tracking from any tracker you feed it
- One render path for live and offline, with bit-identical output however frames are chunked

**Physics-based audio**

- Modal analysis of closed meshes and closed-form bars, plates and blocks
- Modal synthesis with impacts, scrapes and rolling driven by contact forces
- Fracture, and plain-data material acoustics
- Recorded layers: one-shots, seamless loops and granular clouds driven by the same physics

**Bring your own audio**

- Any file Core Audio reads goes straight in as a source
- Place it in a room and render a binaural file, in the app or from code

## Marathon Spatial Studio

A native macOS 27 app built on the library: draw a room, place sources and sounding bodies, and hear the result on
headphones, or export it to a binaural WAV. Everything it plays or exports is rendered by the library.
See the [Studio README](apps/MarathonSpatialStudio/README.md).

![A stone nave in Studio's plan view, with three sources, two blocks, traced early reflections drawn by order and the room's reverberation estimate per octave band](docs/images/studio-room.jpg)

![The physics playground: a brass chime, a glass pane, a hardwood plank and a thunder sheet, each with its modes charted by frequency and decay](docs/images/studio-playground.jpg)

![The material editor: wood panelling's absorption per octave band, scattering and transmission](docs/images/studio-materials.jpg)

## Requirements

- macOS 27 or later
- Apple M3 or later
- The macOS 27 SDK to build

There are no other platforms and no portability layer, by design. If you need Windows, Linux or mobile, or engine
plug-ins today, [Steam Audio](https://valvesoftware.github.io/steam-audio/) is the established choice. See the
[feature comparison](docs/COMPARISON_STEAM_AUDIO.md).

## Quick start

```sh
python3 demo/synthesize_demo_content.py demo/generated --verify
```

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
build/examples/orbit_offline orbit.wav
```

Then open `orbit.wav` in any player. The file examples run offline. The three live examples require an explicit `--play`.

The smallest use of the library:

```c
ms_engine_desc desc;
ms_engine_desc_default(&desc);
ms_engine* engine;
ms_engine_create(&desc, &engine);

ms_hrtf* hrtf;
ms_hrtf_create_sphere(0.0875f, desc.sample_rate, &hrtf);
ms_engine_set_hrtf(engine, hrtf);
ms_hrtf_release(hrtf);

ms_buffer buffer;
ms_buffer_load_file(engine, "sound.wav", &buffer);

ms_source source;
ms_source_create(engine, &source);
ms_source_set_buffer(engine, source, buffer, 0, 0);
ms_source_set_pose(engine, source, (ms_vec3){1, 0, -2}, (ms_vec3){0, 0, 0});
ms_source_play(engine, source, 0);
ms_engine_commit(engine);

ms_engine_render(engine, left, right, frames);
```

## Documentation

- [Upgrade and validation tracker](docs/UPGRADES.md)
- [Building](docs/BUILDING.md)
- [API guide](docs/API.md)
- [Examples](examples/README.md)
- [Feature comparison with Steam Audio](docs/COMPARISON_STEAM_AUDIO.md)
- [Contributing](CONTRIBUTING.md)

## Listening

Generate [eleven level-matched comparisons](docs/LISTENING_CHECKS.md) with
`build/ms_listening_pack build/listening`. Import that folder in Studio’s **Listening Checks** window.
The [benchmark guide](docs/BENCHMARK_LISTENING.md) covers offline metrics and blind trials.

- **Turn off your headphones' own spatial mode**, and any spatial setting in macOS, for this output. A second
  spatializer on top of a binaural signal blurs both.
- **Try several HRTF sets.** Generic HRTFs have real limits on elevation and front-back cues, because everyone's
  ears differ. Choosing a set that suits you, and head tracking, both help.
- Measurements prove the cues are correct. Only your ears can judge whether it sounds real.

## Feature status

Marathon Spatial is being built in the open, and not everything above runs yet.

| Feature | State |
|---|---|
| Modal analysis, synthesis, contact, fracture and material acoustics | In the tree, with CPU tests |
| Reflection tracing on the CPU | In the tree, with CPU tests |
| Reflection tracing with Metal ray tracing | [Offline CPU comparison passed on M5](docs/UPGRADES.md) |
| Eight-band early reflections, 62.5 Hz to 8 kHz, on direct and shared voices (`ms_source_set_reflections_octave`) | In the tree, with CPU tests against the previous renderer (within 2e-6 of each block's peak; bands bit-identical); the path for new code and the default in new Studio projects; at 64 sources about the cost of the three-band path at 48 voices on an M5 ([Performance](docs/PERFORMANCE.md#paired-reflection-cost)). Not listened to |
| Late reverb, room acoustics and portals | In the tree, with CPU tests |
| Convolution reverb from the traced energy field, hybrid with the feedback network | In the tree, with CPU tests; on by default in Studio |
| Edge diffraction, one or two edges, validated by rays | In the tree, with CPU tests; on by default |
| Baked probes: reverb fields and routes, saved as versioned files | In the tree, with CPU tests; through the C API |
| HRTF sets: analytic sphere, SOFA import, `.mshrtf` packs | In the tree, with CPU tests |
| Source, voice and bed rendering, the engine | In the tree, with CPU tests |
| Source extent for wide sources (`extent_degrees`, 0 to 180): four velvet-noise decorrelated points across the width, blurred into the ambisonic mix, at constant energy at the ears | In the tree, with CPU tests (`tests/extent_tests.cpp`) on the spherical head. Not listened to |
| Binaural decode of the ambisonic mix by magnitude least squares (`ms_engine_desc.binaural_decoder`: least squares, MagLS (the default), MagLS + diffuse-field covariance): least squares below a 1.5 to 2 kHz cut-on by order, magnitudes fitted above | In the tree, with CPU tests (`tests/magls_tests.cpp`) on the spherical head at orders 1 to 3 and against the bundled heads. Not listened to |
| Live Core Audio output | Legacy Studio playback previously heard on a Mac. [Configured route recovery, conversion and latency](docs/OUTPUT.md) tested offline. Hardware changes pending. |
| Physical output profiles | [Five profiles and shared engine stages](docs/API.md#physical-output-and-common-profiles) in C, Swift and Studio. Generic Mac speaker geometry pending model measurements. |
| Apple PHASE | [Isolated bed and source probe](docs/PHASE.md) builds. Automatic output remains native pending parity and hardware checks. |
| Head tracking from headphone sensors, with time-stamped poses, measured motion-to-sound latency (mean, p95) and head-motion prediction (`ms_head_set_orientation_at`, `ms_engine_get_head_latency`, `ms_engine_set_head_prediction`) | In the tree, with CPU tests: in simulation the latency estimate is within one block of the measured delay, and prediction cuts the angular error from 10.9 to 6.4 degrees on average. Not yet checked on real headphones |
| Marathon Spatial Studio | Builds on the library, with offline render tests. Used and listened to on macOS 27 |
| Bundled measured HRTF sets | Four base sets and an 18-head SADIE II selection bank in [`data/hrtf`](data/hrtf/PROVENANCE.md). Use Git LFS for the bank |
| Loudspeaker layouts: VBAP panning and an AllRAD decoder, mono to 7.1.4 and custom | In the tree, with CPU tests; through the C API |
| Crosstalk cancellation on two speakers: 2x2 inverse with one constant regulariser, fitted over nearby head positions including turn and height, band-limited, 5.3 ms of delay; design swaps crossfade over 4 blocks as the head moves; optional desk reflection in the plant | In the tree, with CPU tests and a 375-position robustness grid; designed on the engine's HRTF set or a spherical head (29 to 30 dB at the centre for 10 and 15 degree spans); in Studio as 3D speakers, with a manual seat and a one-time camera measurement. Not yet listened to |
| Camera position tracking that steers the canceller | In the tree; the box-to-position maths is tested. The camera path has not run |
| Multichannel live output: a channel per speaker, layout read from the device | In the tree, with CPU tests of the layout mapping and channel writing. Not yet run on a multichannel device |
| Plain stereo speaker path | In Studio: an equal-power pan with distance gain and no reflections |
| Virtual bass for small speakers: 2nd to 4th harmonics of the band they cannot play, level-independent; on the engine output and alone | In the tree, with CPU tests; through the C API (`marathon_spatial_bass.h`) and in Studio for speaker output. Not listened to |
| Output dynamics for games: stereo-linked look-ahead compressor (RMS mid detector, soft knee; cinematic, night mode, small speakers), ITU-R BS.1770-4 loudness meter (momentary, short-term, gated integrated) and slow loudness normalisation to a target | In the tree, with CPU tests (meter calibration within 0.01 LU at 44.1/48/96 kHz); through the C API (`marathon_spatial_dynamics.h`), on the engine output before the limiter. In Studio. Not listened to |
| Equal-loudness compensation for quiet listening: the ISO 226:2023 contour difference between the listening and the reference level (83 phon), as five fitted biquads (within 0.74 dB of the target from 40 Hz to 12 kHz at 40 to 80 phon), gliding with the volume; bit-exact passthrough when off or at the reference | In the tree, with CPU tests; through the C API (`marathon_spatial_loudness.h`), on the engine output and in Studio. Not listened to |
| Stereo virtualizer for headphones: plain stereo (music, interface, cinematics, voice chat) as two virtual speakers at +-30 degrees (10 to 45) through any HRTF set, a few early reflections, mono bass under a crossover, width; crossfaded on/off and parameter changes, bit-identical when off | In the tree, with CPU tests on the sphere head (`marathon_spatial_virtualizer.h`, `ms_virtualizer_*`). On a dedicated engine bus and in Studio. Not listened to |
| Latency measurement: a log chirp and a GCC-PHAT delay estimate, for aligning a controller speaker with the main output | In the tree, with CPU tests (`marathon_spatial_latency.h`). The host records |
| Speaker and room calibration for 2.0/2.1 with one microphone: log sweeps, GCC-PHAT alignment, Farina deconvolution, a moving-microphone power average with outlier rejection; per-speaker parametric correction to a target (boost capped at 6 dB, cut-mostly below 250 Hz, nothing above 10 kHz), trims, delays, subwoofer level, polarity and delay at the crossover; a per-speaker output stage in the engine; an optional speaker plant for the crosstalk canceller | In the tree, with CPU tests on synthetic rooms (corrected in-room response within 0.94 dB at 1/3 octave, 200 Hz to 10 kHz; arrivals within 0.07 samples); through the C API (`marathon_spatial_speaker_cal.h`). In Studio with response plots. Real microphone validation pending |
| Head-width fit of any HRTF set; a front-or-behind listening test that picks a set (Studio) | In the tree, with CPU tests. Not listened to |
| HRTF catalogue and an adaptive listening test: per-head features (ITD, ILD, pinna notches, sizes), ranking by measured head size, and a front/back and up/down tournament that narrows many heads in about 20 sounds (Studio "Find My HRTF") | In the tree, with CPU tests; a simulated listener's own head is found in 55 of 60 runs. Not yet tried with a real listener |
| Headphone correction EQ from Equalizer APO / AutoEq files (up to 16 filters and a preamp, on the finished pair) | In the tree, with CPU tests; through the C API (`marathon_spatial_eq.h`) and in Studio for headphone output. Not listened to |
| Headphone room floor matched to the listener's room: presets (treated studio, living room, bedroom, office, large room) or a fit from a recorded impulse response (RT60, DRR, brightness), late-tail coherence from the HRTF set, drier with head tracking | In the tree, with CPU tests (preset RT60 within 3 %, DRR within 0.5 dB); in Studio as "Your room". Not listened to |
| Apple spatial mixer stage for AirPods: the engine's 7.1.4 bed through `AUSpatialMixer` with Apple head tracking and, with the entitlement, the listener's personalised HRTF; its settings read back (`ms_apple_spatial_get_state`), its own reverb off | In the tree; in Studio as the AirPods output. Not checked with the personalised profile |
| Objective evaluation (`marathon_spatial_eval.h`): band coherence and levels, IACC, ISO 3382 decay and clarity, colouration, crosstalk separation, a sagittal-plane localisation model and externalisation cues, re-implemented from the published methods | In the tree, with CPU tests (`tests/eval_tests.cpp`). The localisation model is not calibrated against its paper's data |
| Head pose conditioning (`marathon_spatial_head.h`): a 1-euro filter on orientation and a re-centre only on request, never automatic | In the tree, with CPU tests (`tests/head_motion_tests.cpp`) |
| Binaural late reverberation: each room network's tail at the HRTF set's diffuse-field coherence, through allpass-compensated crossovers | In the tree, with CPU tests. Six-band legacy mode, plus [optional third-octave matching and convolution decode](docs/LATE_FIELD.md) |
| Route latency harness (`tools/route_latency.mm`): an output's presentation latency from a chirp, a microphone and GCC-PHAT. Plays sound; built only with `MARATHON_SPATIAL_BUILD_LATENCY_HARNESS=ON`, plays only with `--play` | In the tree; compiled, not yet run |
| Audio to haptics: any sound to a two-hand vibration stream (low band passed through, one pitch-matched carrier for the rest, a burst per onset, presets per kind of sound) | In the tree, with CPU tests; through the C API (`marathon_spatial_haptics.h`) and in Studio's Haptics workspace. Never felt on a controller; every value is a starting point |

Tests measure cues, levels and timing, and the author has listened to the result on headphones through Studio.

## Licence

Apache-2.0: see [LICENSE](LICENSE) and [NOTICE](NOTICE). Third party components keep their own licences, listed in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md), including the citation the MIT KEMAR set asks for. Demo sounds are synthesized and dedicated to the public domain
under CC0-1.0, with [provenance](demo/PROVENANCE.md).
