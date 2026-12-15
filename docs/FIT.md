# Opt-in fit experiments

The near-field renderer already uses each cooked set's `headRadius`; it is not universally fixed to one population radius. Legacy cooking estimates that radius from the maximum onset ITD. The new internal `BuildOptions::robustHeadRadiusFit` option instead attempts a median Woodworth radius fit across near-horizontal directions at least 20 degrees away from the median plane. It needs eight plausible estimates, at least three from each side, and rejects excessive median absolute deviation. An explicit `headRadius` always wins; inadequate fit evidence falls back to the existing cook behavior. Defaults and cooked-file format remain unchanged.

`fitHeadRadiusFromItd` exposes the estimated radius, accepted-direction count and median absolute deviation for offline inspection. A zero radius means insufficient or inconsistent evidence. This remains a spherical approximation inferred from far-field onset timing; it does not fit measured near-field pinna response or establish perceptual improvement. The radius limits and spread threshold are conservative experiment bounds, not a published population-fit validation. Test coverage checks known-radius synthetic timing, an invalid onset, an in-range outlier, insufficient coverage and a one-sided set. Measured-set cross-validation is reported below. Listening and a near-field measurement remain open.

`designCrosstalkWithDelay` is an internal, explicit modeling-delay experiment. Zero retains the original delay; nonzero values up to one quarter of the filter length choose a causal delay for comparison. It leaves the single constant Tikhonov regularizer, band blending, measured speaker plant, head position and volume independence unchanged. The ordinary `designCrosstalk` remains a wrapper selecting the legacy delay, and tests check its impulse responses are exactly equal to the zero-option path.

At 48 kHz, the default test reduced modeling delay from 256 to 128 frames (5.33 to 2.67 ms). In the existing spherical center-seat evaluation, mean separation fell from 29.158 dB to 25.175 dB, a 3.984 dB loss. This supports retaining the default. A shorter filter delay is not recommended without measured-plant, off-center grid, transient, boost and listening evidence for the selected band. Toe-in and a calibrated asymmetric physical speaker installation have not been validated by this test.

`tests/fit_tests.cpp` is offline and does not link live output. It checks robust fit rejection, finite candidate taps, an invalid delay bound, legacy identity, and quantitative separation readback. The local test passed; this is model-based evidence only. There is intentionally no production C API setter, automatic delay reduction, camera-yaw control, volume-dependent adaptation or claim of reduced latency at unchanged quality.

Pass `--radius-fit robust` to the offline cooker to opt into the multi-direction fit.
Omit it or pass `--radius-fit legacy` for the original estimate.

## Held-out timing on the 18 measured heads

With `MS_HRTF_BANK` set, `marathon_spatial_fit_tests` sorts directions by their Cartesian
coordinates and holds out every fifth direction in rotation. For each fold, it estimates
both radii from only the training directions. It compares the predicted absolute ear-to-ear
delay with the withheld onset delays within 20° of the horizontal plane, including the
frontal directions and outliers. Each head contributes equally to the final mean.

| Bank | Legacy mean absolute error | Robust mean absolute error | Heads improved |
|---|---:|---:|---:|
| Shipped H3–H20 | 42.30 µs | 26.64 µs | 18 / 18 |
| Reference rebuild | 42.30 µs | 26.65 µs | 18 / 18 |

Neither test needed a fallback in any of the 90 folds. H13 had the largest difference
in the rebuild, from 143.96 to 28.80 µs. The test covers 9,760 held-out directions. It
measures how well a sphere predicts far-field timing for a known head. It does not
establish the true anatomical radius, close-range acoustic accuracy or listening preference.

For an experimental bank, add `--radius-fit robust` to the [bank rebuild](HRTF_REPRODUCIBILITY.md)
and choose a fresh output directory. Rebuilding all 18 heads with this option changed only
the head radius field in each pack. Use the standard build for the reference checksum test.
