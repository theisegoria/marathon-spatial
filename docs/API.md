# API guide

The public C API is in [`marathon_spatial.h`](../include/marathon_spatial/marathon_spatial.h), and its comments are
the reference. Live output is in [`marathon_spatial_output.h`](../include/marathon_spatial/marathon_spatial_output.h).
The physics audio C++ API is under
[`include/marathon_spatial/physics/`](../include/marathon_spatial/physics/). This page explains how the parts fit
together.

## The model

- **Engine:** owns sources, buffers, buses, beds and one selected HRTF set. Create it with `ms_engine_desc_default`
  and `ms_engine_create`.
- **Two sides:** the *control side* is every function except render. It may lock, allocate and take time. The
  *render side* is `ms_engine_render` and any callback the engine invokes. It never locks, allocates or blocks.
- **Publishing:** `ms_*_set_*` calls change a working copy. `ms_engine_commit` publishes all of it as one finished
  snapshot at the next block boundary, so a frame's changes arrive together. Head orientation is the one exception:
  `ms_head_set_orientation` takes effect at the next block without a commit, to keep head tracking latency low.
- **Determinism:** the same calls at the same frame positions give bit-identical output, however frames are chunked
  into render calls. Live and offline rendering use the same entry point.

## Coordinates

Right handed, in metres. +X is right, +Y is up, and -Z is forward at the identity listener. Ambisonic content is
ACN/SN3D (AmbiX).

## A minimal program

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

Every call that can fail returns an `ms_status`. `ms_status_string` names it. The [examples](../examples/README.md)
check each one.

## HRTF sets

| Function | Use |
|---|---|
| `ms_hrtf_create_sphere` | Analytic rigid sphere. Needs no data, and is a neutral fallback and a reference |
| `ms_hrtf_load` | A cooked `.mshrtf` pack |
| `ms_hrtf_import_sofa` | Your own AES69 SOFA file of type `SimpleFreeFieldHRIR`. Not for the render side |
| `ms_hrtf_save` | Writes a set as an `.mshrtf` pack |

Sets are immutable and reference counted, and one set can serve several engines. `ms_engine_set_hrtf` builds the
ambisonic decoder, which can take a second, and the change crossfades once committed.

Generic HRTFs have real limits on elevation and front-back cues. Trying several sets and using head tracking both
help.

## Sources

`ms_source_params` covers the direct path: position, velocity and Doppler, directivity, distance model, ISO 9613-1
air absorption, near-field, propagation delay, filters, three-band EQ, bus and sends. `ms_source_set_pose` updates
position alone.

| Spatial mode | Use |
|---|---|
| `MS_SPATIAL_HRTF` | Direct convolution, falling back to the ambisonic mix past `max_hrtf_voices` |
| `MS_SPATIAL_AMBISONIC` | Always the shared mix, for dense crowds and debris |
| `MS_SPATIAL_PAN` | Head-locked equal-power stereo, for interface sounds |

A source gets audio from a buffer, or from `ms_source_set_callback` on the render side. Physics audio uses the
callback. `ms_source_play` takes an absolute frame, so starts are sample accurate.

## Reflections

`ms_source_set_reflections_octave` publishes up to `MS_MAX_REFLECTION_TAPS` early reflections for any spatial source, direct
or shared, each with a delay, an arrival direction and eight octave-band gains (62.5 Hz to 8 kHz). It is the path for new code,
and `ms_acoustics_source_taps_octave` fills its taps from a traced scene. `delay_seconds` is how long after the direct sound
the reflection arrives, (reflected path - direct path) / speed of sound, never the absolute path time. The same value is right
with `propagation_delay` on or off. A path that persists must keep its slot index, because delay and gain glide from the old
value. The first call allocates the source's band history, about 256 KiB, on the control thread.

`ms_source_set_reflections` is the legacy path, kept for existing code: three band gains (below 400 Hz, middle, above 2.5 kHz),
for sources holding a direct voice. A ray tracer publishes either, and you can also write them yourself: see
[`bring_your_own_audio.c`](../examples/bring_your_own_audio.c).

## Beds and buses

- **Beds** are higher-order ambisonic layers, decoded through the selected HRTF. A bed can be fixed to the world or
  locked to the head.
- **Buses** mix stereo into a parent, with gain and filters. `ms_bus_set_processor` adds in-place processing on the
  render side, which is where a reverb lives.
- `ms_bed_set_bus` scales a bed by a bus and its parents. Reflections and overflow voices follow their source's bus the
  same way, so muting a group mutes all of them. Sends are the host's to scale: they go to the bus you name.
- `ms_engine_set_block_callback` runs once per block on the render side, before any source is pulled, whether or not
  anything is playing. Physics audio runs from it: pass `ms_physics_block_callback` with the `ms_physics` as user.

## Physics audio

Physics audio is a separate C++ layer that needs no engine. `ModalSynth` renders bodies into any buffer, and a source
callback places the result in space.

- **Models:** `analyticModalModel` gives closed-form bars, plates and blocks. `analyzeModal` solves a closed mesh at
  cook time. Models serialize with `encodeModalModel`.
- **Excitation:** `ModalSynth::excite` strikes a body with an impulse and a contact time, which
  `hertzContactSeconds` can estimate. `ModalSynth::drive` applies a continuous force for scrapes and rolling.
- **Materials:** `materialPresets` gives plain-data starting points. A host passes its own values in the same
  structs. The figures are typical handbook values, not measurements of a sample.
- **Threading:** a `ModalSynth` has a single owner and is not thread-safe. `registerModel` allocates, so do it at load
  time. `excite`, `drive`, `stop` and `render` do not allocate.

- **Recorded layers:** `SampleLayers.hpp` plays one-shots, seamless loops and granular clouds over any loaded sample,
  with any parameter mapped onto gain, pitch, filter and grain controls, so your own recordings can follow the
  physics too.
- **Live use:** `PhysicsStream` in `Stream.hpp` takes physics facts from one control thread and hands each modal voice
  to its own spatial source. Posting and pulling never lock or allocate.

Contact and fracture helpers are in `Contact.hpp` and `Fracture.hpp`.

From C, [`marathon_spatial_physics.h`](../include/marathon_spatial/marathon_spatial_physics.h) offers the same
features through `ms_physics_create`, `ms_physics_model_box`, `ms_physics_model_mesh`, `ms_physics_impact` and
`ms_physics_contact_update`.

## Live output

Live output is a separate library target, so offline users and tests link code that cannot open a device.

```c
float rate;
ms_output_default_sample_rate(&rate);
/* Create the engine at this rate. */
ms_output* output;
ms_output_create(engine, NULL, &output);
ms_output_start(output);
```

`ms_output_create` fails with `MS_ERR_RATE_MISMATCH` if the device rate differs from the engine's.

## Telemetry

`ms_engine_get_stats` reports levels, voice counts, overs and faults. `ms_engine_get_op_counts` counts render-side
operations, which gives a budget that does not depend on the host machine's speed.

## Physical output and common profiles

Include `marathon_spatial_profile.h`. Legacy constructors keep their original behaviour.
For a desk pair, select the stereo profile, adjust it if needed, then commit.

```c
ms_output_profile profile;
if (ms_output_profile_init(MS_PROFILE_DESK_STEREO, &profile) == MS_OK) {
    profile.crosstalk.enabled = 1;  // Only when the listener explicitly requests it.
    if (ms_engine_apply_output_profile(engine, &profile) == MS_OK)
        ms_engine_commit(engine);
}
```

| Profile | Assumption |
|---|---|
| MS_PROFILE_HEADPHONES | One native binaural render. Disable extra headphone and system spatialization. |
| MS_PROFILE_BUILT_IN | Generic narrow pair, 10° each side, 0.5 m. No per-model measurements implied. |
| MS_PROFILE_DESK_STEREO | Desk pair, 30° each side, 0.8 m. |
| MS_PROFILE_EXTERNAL_SUB | Two-channel output. The speakers manage the downstream subwoofer. |
| MS_PROFILE_DISCRETE_2_1 | Dedicated L, R and sub channels, initially split at 80 Hz. |

Use `ms_output_classify_device` for a recommendation before playback. Two reported channels alone do
not identify a physical setup. Leave the choice to the listener on ambiguous USB or Bluetooth routes.
Check `ms_output_device_sub_channel` before choosing discrete 2.1. A stereo render stays full range.
For file rendering with a discrete sub use `ms_engine_render_2_1`, preserving its third output.

A preset starts without dynamics, normalization, cancellation or virtual bass. The speaker path normally
uses the stereo speaker layout. Enabling cancellation instead sends the binaural pair through the inverse
speaker filters. Calibrated hosts can supply the measured plant via `ms_engine_set_crosstalk_speakers`.
Hosts managing their own layouts and stages can declare only the physical destination with
`ms_engine_set_output_target`. Submit profile edits on a serialized control thread, then commit.

## Shared processing order

A dedicated non-master plain stereo bus can use `ms_engine_set_virtualizer`. Never feed finished
binaural audio into that bus. The engine follows HRTF changes and owns all processor lifetimes.
The room floor mixes on the headphone master. Cancellation and virtual bass precede discrete bass
management. Speaker calibration or headphone EQ precedes quiet listening (`ms_engine_set_loudness_comp`),
linked dynamics, loudness normalization and the peak limiter. Hardware-rate conversion comes last.
Use NULL to disable an optional stage. Incompatible setters return `MS_ERR_UNSUPPORTED` on configured
destinations. The original standalone objects remain available.

See [configured live output](OUTPUT.md) for route service, format changes and latency reporting.

## Swift, routing and head motion

`SpatialOutput(engine: engine)` retains its strict fixed-device behaviour.
Use `SpatialOutput(engine: engine, policy: .automatic)` for the recoverable route.
On a serial background queue, call `try output.service()` about every 250 ms, including after
a recoverable failure. Read `output.route` after each call for transport, generation, cause,
degraded Bluetooth format and latency. Keep the output and engine alive for the session.
A supplied device UID pins recovery to that device. The optional `.phase` policy currently
reports unsupported. The [PHASE diagnostic](PHASE.md) remains a separate program.

```swift
let engine = try SpatialEngine()
try engine.apply(.headphones)
let stereo = try engine.makeBus()
try engine.setVirtualizer(on: stereo, angle: 30)
try engine.setQuietListening(volumeDB: -18)
try engine.commit()
```

Only plain, head-locked stereo sources should feed this bus. For speakers, use
`.builtIn`, `.deskStereo`, `.externalSub` or `.discreteSub`. Cancellation requires
`try engine.apply(.deskStereo, cancellation: true)` and suitable speaker geometry.

For optional sensor motion, add NSMotionUsageDescription to the host app. Construct
`HeadTracker(engine: engine, smoothing: true)` only for native headphones. Check
`isAvailable` before starting. Use `isTracking` for recent pose delivery. Enable prediction
through `setHeadPrediction(enabled:)`. Throwing away stale poses restores a static
listener. Recenter on explicit input. Stop the tracker before switching to speakers or
the manual Apple spatial mixer. The camera seat measurement provides a position only.
