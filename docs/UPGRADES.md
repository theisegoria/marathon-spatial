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
| 1.6 Developer experience | Corrected Studio and bank status. CI checks all 18 heads. Live examples and Swift coverage pending. |
| 1.7 Motion | Prediction and filtering have synthetic tests. Sensor verification pending. |
| 1.8 Hardware | Desk listening, route latency, seat, calibration and CPU versus Metal comparisons pending. |
| 1.9 M3 | [Profile matrix](PERFORMANCE.md) exercised on M5. Base M3 measurements and budgets pending. M5 timings apply only to the M5. |
| 2.1–2.2 Late field | [Opt-in diffuse tail and convolution decoder](LATE_FIELD.md) meet the third-octave target in three offline fixtures. Listening pending. |
| 2.3 Workers | Requires base M3 baseline before parallel scheduling. |
| 2.4–2.7 Propagation | [Eight-band shared reflections](CORE.md), [air filtering](AIR.md) and [fit experiments](FIT.md) tested offline. Shorter cancellation lost separation. |
| 2.8 HRTF tools | [Deterministic fixture](HRTF_REPRODUCIBILITY.md) passes two pinned builds. Full archive recook pending. No shipped pack changed. |
| 3.1–3.3 Personalization and comparison | [Blind trials and acoustic comparison kit](BENCHMARK_LISTENING.md) available. Listener results, cleared EQ profiles and matched external renders pending. |
| 3.4 Camera orientation | Deferred for freedom-to-operate review. Speaker steering remains position-only. |
| 3.5 Built-in speakers | Requires measurements for each supported Mac model. |

## Baseline on Apple M5

At v0.3.0, the one-second busy scene produced `a1e06e5851fdb5f6` across four runs and chunkings.
The 18-head simulation completed with four seeds. The model's mean quadrant error was 38.4% with
the default set and 28.9% with the bank shortlist. These are simulated localization estimates.
