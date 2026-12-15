# Opt-in late-field improvements

These paths are experimental and **off by default**. CPU measurements establish
signed diffuse coherence; they do not establish listening quality, externalization,
or real-time cost on the base M3. Existing six-float callers retain the six-band
path. No device is opened by the regression executable.

## Feedback-network tail

After `ms_acoustics_reverb_prepare`, query the selected HRTF at
`ms_late_coherence_third_octave_hz` (21 centres, 100–10000 Hz) with
`ms_hrtf_diffuse_coherence`, then pass the values to
`ms_acoustics_set_late_coherence_third_octave`. This setter performs a bounded
control-side fit; do not call it in an audio callback. Querying all centres requires
an HRTF sample rate above 20 kHz. Values are clamped to [-1,1]; nonfinite values
become zero. Either coherence setter with NULL disables shaping; last setter wins.

Simply adding crossover bands did **not** meet the target. Two fixed orthogonal
FDN tap projections have unequal modal power in narrow bands. The opt-in path
rotates these projections, preserving instantaneous summed power and leaving the
feedback/decay network untouched. Rotation is 17.3 Hz, reverses direction every
second to avoid a persistent spectral bias, and uses a sample counter independent
of host buffer boundaries. The mixing gains are fitted to the actual responses
of the phase-compensated third-octave crossover tree rather than treating the
bands as rectangular. Fit gains are bounded; arbitrary discontinuous supplied
curves are not guaranteed to be reproduced. The renderer allocates nothing.

The modulation and the extra crossover cost both require listening/performance
review. The measurement below is a stationary diffuse-tail test; it does not prove
the 0.1 bound for every room, decay time, sample rate, input or short isolated tail.

## Convolution tail

The public stereo fallback uses frequency-independent virtual microphones. For an
ideal diffuse FOA field its coherence is zero, not a frequency-specific negative
band. The reported negative band is reproducible in the **HRTF FOA bed decode**.
A negative value itself is not a defect: measured HRTFs also have negative diffuse
coherence. Error must be measured against the signed reference.

The new `ms_acoustics_set_convolution_hrtf(acoustics, hrtf)` is a dedicated diffuse
FOA stereo decoder. Call it on the control thread with rendering stopped. It
copies the selected HRTF into filters, so the caller can release the HRTF afterward.
NULL restores virtual microphones. A sample-rate mismatch is rejected. Reapply it
when selecting another HRTF. It requires the core HRTF designer; an acoustics-only
standalone build rejects a non-NULL HRTF.

The decoder starts from MagLS and matches the full-band 2×2 diffuse covariance:
`D_new = sqrt(C_HRTF) inverse(sqrt(C_decode)) D`. The matrices are Hermitian, include
complex cross spectra and quadrature weights, and use a small trace-relative
regularizer. Unlike the existing directional decoder, this correction also applies
below the MagLS transition. It preserves signed reference coherence instead of
clamping negative values away. Four partitioned convolvers apply the resulting
FOA-to-ear filters. Listener orientation rotates the world FOA before decoding.
It adds 64 samples of convolution latency. `process_ambisonic` bypasses this decoder
and continues exporting unchanged world-frame FOA; callers must choose that export
or this stereo path, not both. This is a diffuse-tail decoder, not a new default
for directional source beds.

## Reproduction and measured result

Build `marathon_spatial_late_field_tests` with examples disabled. Run:

```sh
./marathon_spatial_late_field_tests data/hrtf/mit_kemar.mshrtf data/hrtf/sadie2_h3.mshrtf
```

CTest runs the sphere and both bundled measured heads. Missing supplied files fail the test. The test uses a
deterministic 12-second signal at 48 kHz, discards the first second, and calls
`ms_eval_coherence` at one-third-octave bandwidth. Its reference comes directly
from `ms_hrtf_diffuse_coherence` at each centre. Reference point samples and
band-averaged measurements are deliberately reported separately.

Measured on 15 December 2026, maximum absolute signed-coherence errors:

| HRTF | Fine FDN, 200–800 Hz | Dedicated FOA tail, 0.8–2.5 kHz |
|---|---:|---:|
| Sphere, radius 87.5 mm | 0.0561 | 0.0677 |
| MIT KEMAR | 0.0573 | 0.0471 |
| SADIE II H3 | 0.0609 | 0.0380 |

Both columns assert <=0.1 per tested third octave. The test also prints legacy
FDN and existing LS, MagLS and MagLS+covariance FOA measurements. The legacy
sphere FDN reaches 0.4853 error in this test. Existing covariance decoding corrects
the upper band but retains errors below its transition; the SADIE H3 case reaches
0.3090 across 0.8–2.5 kHz. The dedicated decoder's results justify keeping it as an
explicit tail option. C API enable/disable and bit-identical bypass regressions
cover the gates; the existing acoustics suite covers the legacy network.

Before enabling either option by default, compare matched-level off/on tails on
headphones, including short decays and tonal excitation. Keep device processing
such as Bose Immersive Audio off. No listening verdict has been recorded here.
