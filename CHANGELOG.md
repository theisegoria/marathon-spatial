# Changelog

Notable changes to Marathon Spatial. Versions follow [Semantic Versioning](https://semver.org); before 1.0, a minor version
may change the API. "Not listened to" and "never felt" in the README mean what they say: a feature with CPU tests has had its
numbers checked, not its sound or its feel.

## Unreleased

### Changed
- The Studio's interface sounds are now synthesized by `apps/MarathonSpatialStudio/Scripts/interface_sounds.py` and
  released under CC0-1.0. Cue names and lengths are unchanged. Not listened to.
- Eight-band (octave) early reflections are restructured for throughput (`src/core/OctaveReflections.hpp`). The seven
  crossovers and their phase-compensating allpasses run as two four-lane NEON cascades, four samples per section visit, each
  lane doing the shared chain's arithmetic in its order, so the bands are bit-identical to the old one-sample-at-a-time chain;
  the history holds one row of eight bands per sample; a tap interpolates gain-weighted row sums at its fractional delay; and
  all taps enter the ambisonic mix together with every channel of four samples held in registers. A new test
  (`tests/octave_tests.cpp`) renders random scenes (taps appearing, moving, jumping, changing gain and direction, fading,
  faulting, resting) at ambisonic orders 1 to 3 and blocks of 64 to 512 frames through this and the previous renderer: every
  block agrees within 2e-6 of its peak (worst seen 1.04e-6), the same taps fault in the same blocks, under ASan and UBSan too.
  On a busy M5 at 64 sources and 256-frame blocks, the eight-band reflections now cost about 1.07 ms of a block, what the
  three-band reflections cost at 48 direct voices, against 3.87 ms before; with every tap's delay, gain and direction moving
  in every block, about 1.4 ms (1.4 times the three-band path). Each engine gains a scratch buffer of 28 blocks of floats
  (57 KiB at 512 frames, 28 KiB at 256); per-source history is unchanged at 256 KiB. Not listened to.
- Eight-band reflections are the path for new code: the default in a new Studio project (a document saved without the
  setting keeps three bands), in the C example and in the documentation, and the Swift wrapper's `setReflections` takes
  `OctaveReflectionTap`. `ms_source_set_reflections`, the three-band path, stays and is unchanged; a host chooses per
  source by the setter it calls.
- The cost test takes `--moving-taps` and a `dry` profile, and `tools/benchmark_profiles.py --moving-taps` passes it on.
- Full-band air absorption (`MS_AIR_ABSORPTION_FULL_BAND`) renders its 256-tap FIR over a contiguous input line, sixteen
  outputs at a time in NEON registers, and computes the per-block coefficient glide as the previous kernel's output faded
  into the new kernel's (the same filter: an FIR is linear in its coefficients). One FIR per block while a source's distance
  holds, two while it changes. Output agrees with the direct per-tap glide to 8.3e-7 at a peak of 0.73 and stays independent
  of chunking. In a host's busy-scene check on an M5 (48 direct voices in a ringing room, a loaded machine) its cost fell
  from about 6 ms to about 1.3 ms of render CPU per 16.7 ms of audio. Per-source storage grows from about 2 to 4 KiB.
  Not listened to; the default stays the legacy shelf filter.

### Fixed
- Eight-band reflections that returned after a rest (every tap withdrawn and faded) replayed up to 170 ms of what the source
  had played before the rest: the band history stopped with the bank and was read again as it stood. The bank now starts
  again from silence (the history is cleared once).
- The haptic band-stage test wrote 16 frames past its tone buffer (AddressSanitizer: heap-buffer-overflow); the library was
  not at fault.

## 0.3.0 - 2026-12-15

Everything since 0.2.0, including the work published after that tag without a release. Every C API change is an addition:
code written against 0.2.0 builds unchanged. Every new feature is off until a host turns it on.

### Added

Spatial audio and evaluation
- Objective evaluation (`marathon_spatial_eval.h`): band coherence and levels, IACC, ISO 3382 decay and clarity (EDT, T20,
  T30, C50, C80, D50), colouration, crosstalk-canceller separation, a sagittal-plane localisation model and externalisation
  cues, re-implemented from the published methods. The localisation model is not calibrated against its paper's data.
- Head pose conditioning (`marathon_spatial_head.h`): a 1-euro filter on the tracked orientation, and a re-centre that
  happens only when the host asks for it.
- HRTF selection bank: the 18 human subjects of SADIE II (Apache-2.0), cooked by `tools/vendor_hrtf.py --bank` into
  `data/hrtf/bank` with a catalogue (`bank.mshcat`), stored through Git LFS, with its manifest in `data/hrtf/bank.tsv`.
  "Find My HRTF" (`ms_hrtf_tournament_*` in `marathon_spatial_hrtf_catalogue.h`) shortlists from it: an adaptive front/back
  and up/down test that narrows a field of heads in about 20 sounds.
- `ms_apple_spatial_get_state`: what Apple's spatial mixer reports it was set to (output type, bed mode, its own reverb, head
  tracking, personalised HRTF, latency), so a host can prove there is one spatialiser and one head tracker.
- Headphone EQ from Equalizer APO / AutoEq files, output dynamics with an ITU-R BS.1770-4 loudness meter and normalisation,
  ISO 226:2023 equal-loudness compensation, a stereo virtualizer, source extent, MagLS binaural decoding, a headphone room
  floor matched to the listener's room, head-tracking latency measurement and prediction, the HRTF catalogue, single-microphone
  speaker and room calibration with a per-speaker correction stage (`ms_engine_set_speaker_correction`), and a robust
  crosstalk canceller.
- Audio to haptics, virtual bass for small speakers, the Apple spatial mixer stage for AirPods, a measured-HRTF crosstalk
  plant, head-width fit of any HRTF set and latency measurement by chirp and GCC-PHAT.
- Binaural late field: room tails at the HRTF set's diffuse-field coherence.
- 2.1 output: bass management (Linkwitz-Riley crossover, sub gain, `ms_engine_render_2_1`) and 2.1 devices, rendered into the
  device's labelled channels.
- Stereo speakers at run time: a headphone engine switches to a two-speaker layout and back.
- Physics: models and surfaces register while the stream renders, and drive post-processing through the stream.
- Route latency harness (`tools/route_latency.mm`): an output's presentation latency from a chirp and a microphone. Built only
  with `MARATHON_SPATIAL_BUILD_LATENCY_HARNESS=ON`, and plays sound only with `--play`. Compiled, not yet run.
- A cost test (`tests/cost_tests.cpp`) with median-based guards on render time per block.

Haptics and voice
- Contact haptics (`marathon_spatial_contact_haptics.h`): vibration synthesised from a simulation's contacts for two
  hand-held wide-band actuators. Impacts from the Hertz contact time and the struck body's modes, stick-slip scrapes, rolling
  textures, equal-felt-intensity weighting, and per material-pair rows as data (`data/haptics/contact_haptics.cfg`).
- Haptic mix (`marathon_spatial_haptic_mix.h`): a bus graph with volume, priority and mute, sidechain and external ducks with
  hold, stacking snapshots, a bass-handoff policy between speakers and actuators, a band stage, mono fold and a direction cue.
- Failure precursors (`marathon_spatial_precursor.h`): creaks, pings, groans, crackles and fibre breaks from how hard a
  structural element is working, as sound and as vibration from one state and one sample clock.
- Radio voice (`marathon_spatial_radio.h`): a voice through a hand-held radio, comms set or small speaker. A band-limited
  channel, soft clipping, carrier hiss and squelch, each a parameter.
- Trigger-break prediction (`marathon_spatial_trigger.h`): predicts the moment a trigger pull breaks from the last input
  reports, so a host can start the response a haptic route's latency early, with a cancel path and statistics.
- MaterialVoice (`physics/MaterialVoice.hpp`): a recorded contact sound shaped by the physics that caused it.

Studio
- A generated Xcode project (`MarathonSpatialStudio.xcodeproj` from `project.yml`; `xcodegen generate` remakes it).
- For the Game panel in the Haptics workspace: simulation grips, failure precursors, a controller speaker with radio voice and
  its preview, and the haptic mix. Each writes nothing to the project until it is turned on.
- Speaker calibration with response plots (2.0 and 2.1), an HRTF library browser, decoder and ambisonic order controls, the
  haptic bass handoff, a Speaker EQ stage in the signal chain, an Output section, A/B compare, a hits ruler and "Your room".
- Interface sounds: six short cues, silent while the transport plays and during calibration and listening tests. Their
  provenance is in `apps/MarathonSpatialStudio/Resources/Sounds/PROVENANCE.md`.
- Design tokens, tabbed Settings, and a window that fits the screen.

### Changed

- The binaural late field and its coherence are two separate settings. The coherence crossover gains allpass compensation, which
  cuts its level ripple from 3.7 dB to 0.4 dB.
- Studio's haptic settings type is `HapticFeelSettings`. Project files from 0.2.0 open unchanged: the new fields are optional
  and are written only when used.
- Deprecated macOS 27 `AVAudioEngine` calls replaced in Studio.

### Fixed

- `ms_version_string()` reported 0.1.0 in the 0.2.0 release. It now matches CMake's `project()` version, and the core tests
  check that the two agree.
- `ms_contact_haptics_kind` (`MS_CONTACT_HAPTICS_*`) no longer collides with `marathon_spatial_physics.h`'s contact kinds,
  so a host can include both headers.
- Two tests (`room_tests`, `dynamics_tests`) processed a final block past the end of their buffers (found by
  AddressSanitizer; the library itself was clean under ASan and UBSan).
- The Swift package failed to link on the macOS 27.2 SDK (`CGRectGetMidX` undefined in the camera head tracker): its output
  target now links CoreGraphics.
- Two build warnings: a format-flags cast in the Apple spatial stage, and Core Audio output helpers moved out of `extern "C"`.

## 0.2.0 - 2026-11-03

Crosstalk cancellation on two speakers, which follows the listener's position; loudspeaker layouts from mono to 7.1.4 with VBAP
and an AllRAD ambisonic decoder; multichannel live output; baked probes for static scenes; edge diffraction around live
geometry; hybrid convolution reverb; 3D speakers in Studio.

## 0.1.0 - 2026-11-03

First public release.
