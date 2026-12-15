# Full-band air absorption (opt-in)

`ms_engine_set_air_absorption_quality(engine, MS_AIR_ABSORPTION_FULL_BAND)` prepares an immutable minimum-phase FIR bank on the control thread. Publish the setting with `ms_engine_commit`. `MS_AIR_ABSORPTION_LEGACY` selects the original two-shelf approximation and remains the default. The engine description still supplies temperature and humidity; pressure uses the existing ISO implementation's 101.325 kPa default.

The bank samples the full ISO 9613-1 curve on a 2048-point frequency grid and creates 256-tap minimum-phase filters using a real-cepstrum construction. It stores one filter per effective metre from zero through 256 m. Effective distance is source distance times `air_absorption`. Runtime interpolates adjacent kernels and ramps coefficient changes over a render block. All FFTs, exponentials, filter design and allocation happen in the setter; render-side state is fixed-size and retained by each source. The immutable bank lives until engine destruction, including while snapshots reference it.

The filter acts on the direct spatial-source signal after its existing path filters. It does not filter pre-path sends/reflections or pan-only sources. It does not introduce a fixed linear-phase modeling delay; its frequency-dependent phase follows its minimum-phase response. Configure the quality before playback for predictable startup: this experimental API does not promise an inaudible live switch between different filter architectures.

Limits are explicit: effective distances above 256 m clamp to the horizon, designed attenuation floors at −120 dB, and the 256-tap FIR adds substantial per-source CPU work. The bank occupies about 257 KiB, with about 2 KiB of fixed history/coefficient storage per source. This quality option is not a new performance default. M3 capacity and live listening remain unmeasured. For paths beyond the horizon or other atmospheric conditions/rates, measure error and cost before use; the accuracy figures below cover the stated test domain only.

Offline tests reproduce the legacy approximation's 4.575042 dB worst magnitude error at 100 m and reduce the measured full-band worst error to 0.000730 dB. The test sweeps 100 Hz–16 kHz at 48 kHz, 20°C/50% humidity, distances 1, 10, 50, 100, 100.5 and 200 m, excluding targets below −80 dB. It also checks exact identity at zero distance, exact chunk invariance at fixed distance, and the explicit horizon clamp. These are numerical filter-response results, not acoustic or perceptual measurements.

Standalone numerical validation needs no engine build and opens no audio:

```sh
clang++ -std=c++20 -O2 -Iinclude -Isrc tests/air_tests.cpp \
  src/core/Dsp.cpp -framework Accelerate -o /private/tmp/ms-air-tests
/private/tmp/ms-air-tests
```

Define `MS_AIR_ENGINE_TESTS` and link the rebuilt core (plus its dependencies) to additionally check that the default output and explicit legacy selection are bit-identical, and that full-band output is finite and differs at 100 m. This integration mode must use all engine objects built against the new `Engine.hpp`; stale archives are not valid evidence. Shared engine files were syntax-checked in C++20. The standalone numerical checks passed; integration-mode results should be recorded after the owning build completes.
