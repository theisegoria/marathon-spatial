# Full-band air absorption (opt-in)

`ms_engine_set_air_absorption_quality(engine, MS_AIR_ABSORPTION_FULL_BAND)` prepares an immutable minimum-phase FIR bank on the control thread. Publish the setting with `ms_engine_commit`. `MS_AIR_ABSORPTION_LEGACY` selects the original two-shelf approximation and remains the default. The engine description still supplies temperature and humidity; pressure uses the existing ISO implementation's 101.325 kPa default.

The bank samples the full ISO 9613-1 curve on a 2048-point frequency grid and creates 256-tap minimum-phase filters using a real-cepstrum construction. It stores one filter per effective metre from zero through 256 m. Effective distance is source distance times `air_absorption`. Runtime interpolates adjacent kernels and ramps coefficient changes over a render block. All FFTs, exponentials, filter design and allocation happen in the setter; render-side state is fixed-size and retained by each source. The immutable bank lives until engine destruction, including while snapshots reference it.

The filter acts on the direct spatial-source signal after its existing path filters. It does not filter pre-path sends/reflections or pan-only sources. It does not introduce a fixed linear-phase modeling delay; its frequency-dependent phase follows its minimum-phase response. Configure the quality before playback for predictable startup: this experimental API does not promise an inaudible live switch between different filter architectures.

Limits are explicit: effective distances above 256 m clamp to the horizon and designed attenuation floors at −120 dB. The bank occupies about 257 KiB, with about 4 KiB of fixed input-line and coefficient storage per source.

The FIR runs over a contiguous line of the last 255 inputs and up to 256 new ones, sixteen outputs at a time in NEON registers. While a source's effective distance holds, a block costs one 256-tap FIR. While it changes, the coefficient glide is computed as the previous kernel's output faded into the new kernel's, which is the same filter because an FIR is linear in its coefficients: two FIRs per block. Every output sums its taps in the same order with fused multiply-adds, so output does not depend on how a host chunks its blocks. On an M5, a host's busy-scene cost check of 48 direct voices in a ringing room went from about 6 ms of render CPU per 16.7 ms of audio with the earlier per-sample gliding loop to about 1.3 ms, measured on a loaded machine; quiet-machine and M3 figures remain open. This quality option is not a new performance default. M3 capacity and live listening remain unmeasured. For paths beyond the horizon or other atmospheric conditions/rates, measure error and cost before use; the accuracy figures below cover the stated test domain only.

Offline tests reproduce the legacy approximation's 4.575042 dB worst magnitude error at 100 m and reduce the measured full-band worst error to 0.000730 dB. The test sweeps 100 Hz–16 kHz at 48 kHz, 20°C/50% humidity, distances 1, 10, 50, 100, 100.5 and 200 m, excluding targets below −80 dB. It also checks exact identity at zero distance, exact chunk invariance at fixed distance, and the explicit horizon clamp. These are numerical filter-response results, not acoustic or perceptual measurements.

Standalone numerical validation needs no engine build and opens no audio:

```sh
clang++ -std=c++20 -O2 -Iinclude -Isrc tests/air_tests.cpp \
  src/core/Dsp.cpp -framework Accelerate -o /private/tmp/ms-air-tests
/private/tmp/ms-air-tests
```

Define `MS_AIR_ENGINE_TESTS` and link the rebuilt core (plus its dependencies) to additionally check that the default output and explicit legacy selection are bit-identical, and that full-band output is finite and differs at 100 m. This integration mode must use all engine objects built against the new `Engine.hpp`; stale archives are not valid evidence. The CMake target enables this check. Both numerical and linked engine checks passed on the M5 Release build.
