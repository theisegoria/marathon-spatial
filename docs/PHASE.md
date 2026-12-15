# Isolated PHASE architecture probe

`tools/phase_probe.mm` is a standalone diagnostic, separate from production routing. It links Foundation, AVFoundation, PHASE and `marathon_spatial_core`. Bed mode creates one speaker engine and renders its 7.1.4 output once per pull. It does not link the live-output library, install AUSpatialMixer, apply a native HRTF/head rotation, or set up native reverb sends. Production `MS_OUTPUT_FORCE_PHASE` remains unsupported until the integration and listening gates are met.

The implementation was checked against the installed public Apple SDK headers, particularly `PHASESoundEventNodes.h`, `PHASEMixer.h`, `PHASEListener.h`, `PHASEEngine.h` and `PHASETypes.h`. Pull streams require macOS 15. Only deinterleaved float formats are supplied. Build from the repository root:

```sh
cmake -S . -B build -DMARATHON_SPATIAL_BUILD_PHASE_PROBE=ON
cmake --build build --target ms_phase_probe
```

Without `--play`, the executable prints its selection and exits before creating a PHASE engine. Playback is an explicit operator action; the implementation validation compiled and linked this program only and did not execute audio.

For an authorized comparison, run these separately on the same output device and volume, with the headphone vendor's own immersive mode disabled:

```sh
build/ms_phase_probe --play --mode bed --seconds 12
build/ms_phase_probe --play --mode sources --sources 12 --seconds 12
```

The bed path uses one engine-rendered 48 kHz 7.1.4 pull stream into `PHASEAmbientMixerDefinition`, with the SDK's Atmos channel order. It tests an ambient bed rather than assuming a channel mixer will binauralize it. The source path uses twelve mono streams into direct-path-only `PHASESpatialMixerDefinition` instances at matching nominal azimuth/elevation positions. Slot three supplies a tapered 60 Hz full-range center source in both modes. It does not rely on LFE passthrough or enable a crossover. Bed mode reports the channel-summed pre-PHASE RMS during this slot and whether bass energy was observed; this checks the engine feed, not the system output. Their acoustic rendering and level calibration are not presumed equivalent: evaluate and measure loudness before drawing preference conclusions.

Both modes use the same deterministic 100 ms tapered noise burst in each successive 500 ms channel slot, with a 60 Hz burst in the fourth slot. Signal amplitude is 0.025 before PHASE. No music or third-party content is used. Manual engine updates commit all starts together, and source-mode pull callbacks derive sample positions from one host-clock epoch. Bed mode advances one core engine timeline once per pull; it never renders separately for each bed channel. No callback advances a shared engine timeline, and no spatialized output is fed into a second spatializer. In source mode, invalid host timestamps produce silence and a visible counter rather than independently drifting source clocks.

The listener requests automatic orientation tracking; the engine requests always-binaural output. Readback reports those requested settings, prepare/rendering state, pull-node count, callback/frame counts, missing host timestamps, and maximum time spent generating the diagnostic signal. A requested tracking flag is not proof that the device is tracking. The probe reports personalized profile and actual tracking activity as `UNKNOWN`: these SDK properties do not provide that confirmation. Device product names never establish eligibility. A contributor must record device/OS, system spatial-audio settings, observed head-turn stability and a perceptual bed-versus-source comparison before deciding the design.

For a stream-count stress sweep, use source counts 1, 12, 24, 48 and 64 in separate authorized runs (duration is capped at 60 seconds). Counts above twelve repeat nominal directions with reduced per-stream amplitude. Maximum callback time measures diagnostic-signal work only; it excludes PHASE's renderer and cannot establish the M3 voice budget. Use system profiling and output/dropout capture to measure the full renderer. The probe also does not certify personalization, system route changes, seamless source migration, scene acoustics, motion authorization, or an application's complete PHASE integration.

Current evidence: compile/link passed with the installed macOS SDK and `-Wall -Wextra`; no hardware/audio execution. Architectural choice, Apple-headphone personalization, actual head tracking, output levels and M3 capacity remain open. This is a reproducible spike harness, not a production backend or a completed listening verdict.

System output limits: PHASE owns the current system route; this probe neither pins a UID nor controls a headset codec, wireless call profile, external DSP or macOS Spatialize Stereo setting. The 48 kHz stream format is not proof of the hardware sample rate. The pre-PHASE bass metric does not establish bass preservation after PHASE/device rendering; that needs an authorized loopback/measurement recording and a comparison of the 60 Hz segment at matched levels. Keep bass preservation at the device marked UNKNOWN until captured.
