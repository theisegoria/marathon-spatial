# Upgrade and validation tracker

The reference release is v0.3.0 (`5f1bdd5`). Each row distinguishes software coverage from a listening or device verdict.
Changes land on main as they pass their focused checks. Find the exact revision for each update with
`git log --oneline -- docs/UPGRADES.md`. A change to an effect default requires a separate commit with its listening evidence. See the [hardware checks](HARDWARE_CHECKS.md) for remaining device work.

| Item | Implementation and outstanding evidence |
|---|---|
| 1.1 Apple headphones | [Isolated PHASE probe](PHASE.md) compiles. Both dry runs passed. Production requires processing parity and Apple headphone verification. |
| 1.2 Listening checks | [Eleven matched pairs](LISTENING_CHECKS.md) verified offline. Studio records local blind verdicts. Listener evidence pending. |
| 1.3 Output | [Configured output](OUTPUT.md) adds recovery and conversion. Offline converter checks pass. Hardware transitions pending. |
| 1.4 Profiles | Five profiles and incompatible-stage checks pass offline. Device verification pending. |
| 1.5 Output processing | Studio uses the engine-owned output chain. Legacy standalone APIs remain available. |
| 1.6 Developer experience | Corrected Studio and bank status. CI checks all 18 heads. Swift controls, [three native live examples](../examples/README.md) and the PHASE probe build. No examples played. |
| 1.7 Motion | Swift and Studio distinguish fresh motion from static listening. Prediction and filtering have synthetic tests. Sensor verification pending. |
| 1.8 Hardware | CPU versus Metal parity passed on M5. Desk listening, route latency, seat and calibration pending. |
| 1.9 M3 | [Profile matrix](PERFORMANCE.md) exercised on M5. Base M3 measurements and budgets pending. M5 timings apply only to the M5. |
| 2.1 Diffuse tail | [Third-octave feedback network](LATE_FIELD.md) meets the 0.1 error target on three fixtures. Listen for modulation before enabling it. |
| 2.2 Convolution | [Signed covariance decoder](LATE_FIELD.md) meets the 0.1 target on the same three fixtures. Listening pending. |
| 2.3 Workers | Awaiting a base M3 baseline. Rendering remains single-threaded. |
| 2.4 Reflections | [Eight-band shared reflections](CORE.md) cover direct and overflow voices; the path for new code and the default in new Studio projects. Restructured on 18 December 2026: at 64 sources they now cost what the three-band path costs at 48 voices (they cost 2.7 times as much before), in the [paired cost check](PERFORMANCE.md#paired-reflection-cost) on a busy M5. Output agrees with the previous renderer within 2e-6 of each block's peak. |
| 2.5 Near field | [Held-out timing](FIT.md) improved for all 18 measured heads. The fitted-radius option still needs near-field measurements and listening. |
| 2.6 Air | [Optional full-band filtering](AIR.md) reduced worst response error from 4.575 to 0.00073 dB over the tested domain. |
| 2.7 Cancellation | Studio supplies measured speakers when available. [Halving the delay](FIT.md) lost 3.984 dB of simulated separation, so the default remains 5.33 ms. Toe-in and seat checks remain open. |
| 2.8 HRTF tools | [Two pinned builds](HRTF_REPRODUCIBILITY.md) reproduced all 18 packs and the catalogue byte for byte. Shipped assets remain unchanged. |
| 3.1 Personalization | One-frame calibrated width, [blind follow-up and anonymous summary](LISTENING_CHECKS.md) available. No participant results yet. |
| 3.2 EQ | [Exact-name matching of local profiles](../apps/MarathonSpatialStudio/HEADPHONE_PROFILES.md) requires confirmation. Bundled third-party profiles await data-specific redistribution clearance. |
| 3.3 Comparison | [Dry-scene exchange, acoustic metrics and blind trial](BENCHMARK_LISTENING.md) verified with a synthetic control. Matched Steam Audio and PHASE renders pending. |
| 3.4 Camera orientation | Deferred for freedom-to-operate review. Speaker steering remains position-only. |
| 3.5 Built-in speakers | Requires measurements for each supported Mac model. |

## Baseline on Apple M5

At v0.3.0, the one-second busy scene produced `a1e06e5851fdb5f6` across four runs and chunkings.
The 18-head simulation completed with four seeds. The model's mean quadrant error was 38.4% with
the default set and 28.9% with the bank shortlist. These are simulated localization estimates.

## Integration checks on Apple M5

All 37 CPU tests passed with no skips in separate runs against the shipped and rebuilt
banks, each with a real H3 SOFA file. The shipped bank reproduced the v0.3.0 results,
including 28.4% for the four-head tournament. With the rebuilt bank the four-seed
model reported 38.3% mean quadrant error with the default set, 28.3% with
the old four-head tournament and 28.9% with the bank shortlist. The larger shortlist
did not improve the average over the four-head tournament in this run. No human
preferences were inferred from these results.

The listening pack passed validation for 11 pairs, plus separate 12-pair trials for
HRTF preference and an imported synthetic stereo pan. The validator checked WAV hashes,
duration, peaks, silence, loudness differences and metrics. Two validator tests and two
preference summary tests passed.

The Swift package passed two tests. Linked Studio passed 48 render, 107 model and seven
app tests, including non-silent bit-for-bit parity of quiet listening and night dynamics
between Studio and a separate C engine. The full project round-trip exercises all four
experimental acoustic controls. The head-width and EQ tests use injected inputs.

The offline Metal tracer matched the CPU in the initial and moved-instance scenes.
Both comparisons had zero closest-hit, layered-count or walk differences. The 32-source
run reported 704 paths and a 0.464 ms mean host tick (1.112 ms worst). These results apply
to this fixture and machine only. They do not establish listening quality or a base M3 budget.
