# Examples

The four examples below render offline to WAV files. They cannot open an audio device.

| Example | Shows |
|---|---|
| [`orbit_offline.c`](orbit_offline.c) | The smallest complete program: one source, the built-in sphere HRTF, offline render |
| [`bring_your_own_audio.c`](bring_your_own_audio.c) | Your own sound file and optional SOFA HRTF, with early reflections written by hand |
| [`struck_plate.cpp`](struck_plate.cpp) | Physics audio alone: a closed-form plate struck with a Hertz contact time |
| [`spatial_impact.cpp`](spatial_impact.cpp) | Physics audio placed in space: a modal body as a source callback |

For sounds to try, generate the [demo content](../demo/PROVENANCE.md):

```sh
python3 demo/synthesize_demo_content.py demo/generated --verify
```

## Live output

The three [live examples](live_profile.c) print the selected profile and exit without opening a device.
Add `--play` to play six seconds of synthetic moving noise. Check the system route first.

| Program in build/examples | Setup |
|---|---|
| headphones_live | Headphones with built-in immersive modes and extra system spatialization off |
| desk_stereo_live | A centred desk listener with cancellation explicitly enabled |
| discrete_sub_live | An independent hardware sub channel. Refuses a two-channel sub-out setup |

The [PHASE example](../docs/PHASE.md) is a separate opt-in target. It compares a surround bed and
per-source streams and cannot select a production backend.
