# Upgrade and validation tracker

The reference release is v0.3.0 (`5f1bdd5`). Each row distinguishes software coverage from a listening or device verdict.
Changes land on main as they pass their focused checks. Find the exact revision for each update with
`git log --oneline -- docs/UPGRADES.md`. A change to an effect default requires a separate commit with its listening evidence.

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
| 2.1–2.2 Late field | [Opt-in diffuse tail and convolution decoder](LATE_FIELD.md) meet the third-octave target in three offline fixtures. Listening pending. |
| 2.3 Workers | Requires base M3 baseline before parallel scheduling. |
| 2.4–2.7 Propagation | [Eight-band shared reflections](CORE.md), [air filtering](AIR.md) and [fit experiments](FIT.md) tested offline. Shorter cancellation lost separation. |
| 2.8 HRTF tools | [Deterministic fixture](HRTF_REPRODUCIBILITY.md) passes two pinned builds on synthetic and H3 inputs. Full archive recook pending. No shipped pack changed. |
| 3.1–3.3 Personalization and comparison | [Blind trials and acoustic comparison kit](BENCHMARK_LISTENING.md) available. One-frame calibrated width and local confirmed EQ matches added. Listener results, redistributable EQ data and matched external renders pending. |
| 3.4 Camera orientation | Deferred for freedom-to-operate review. Speaker steering remains position-only. |
| 3.5 Built-in speakers | Requires measurements for each supported Mac model. |

## Baseline on Apple M5

At v0.3.0, the one-second busy scene produced `a1e06e5851fdb5f6` across four runs and chunkings.
The 18-head simulation completed with four seeds. The model's mean quadrant error was 38.4% with
the default set and 28.9% with the bank shortlist. These are simulated localization estimates.

## Integration checks on Apple M5

All 37 CPU tests passed with the optional SOFA import run separately on SADIE II H3.
The Swift package passed two tests. Linked Studio passed 48 render, 106 model and seven
app tests, including non-silent bit-for-bit parity of quiet listening and night dynamics
between Studio and a separate C engine. The full project round-trip exercises all four
experimental acoustic controls. The head-width and EQ tests use injected inputs.

The offline Metal tracer matched the CPU in the initial and moved-instance scenes.
Both comparisons had zero closest-hit, layered-count or walk differences. The 32-source
run reported 704 paths and a 0.464 ms mean host tick (1.112 ms worst). These results apply
to this fixture and machine only. They do not establish listening quality or a base M3 budget.
