# Reproducible output workload costs

The no-argument `marathon_spatial_cost_tests` invocation retains the original CTest workload: 64 sources, 48 direct HRTF voices, order-three overflow, twelve reflections per source, 256 frames at 48 kHz, 100 warm-up blocks and 3,000 measured blocks. Its median-under-half-a-block regression guard is unchanged. This is a regression threshold, not proof of a shipping voice budget or M3 performance.

The same executable accepts `--profile direct|overflow|reflections|octave|stereo`, `--block 128|256`, `--sources 1..128` and `--iterations 100..100000`. Direct gives every source a direct HRTF voice, overflow limits direct voices to eight, reflections uses the original 48-voice/twelve-tap setup, and stereo renders a two-speaker engine through the speaker API. The scenarios isolate renderer workloads; they are not automatic device-profile settings or measured product presets. Stereo tests channel rendering, not a calibrated crosstalk plant.

Each run prints `MS_BENCHMARK_JSON=` followed by one JSON object with workload parameters, actual measured-versus-sphere HRTF selection, mean/median/p95/p99/worst milliseconds, period fraction and deadline misses. Human-readable output and the CTest exit status remain available. A median regression failure still emits its metrics. Listener direction changes every sixteen blocks outside the timed render; the seed and input are deterministic. Control-thread setup, route conversion, device latency, PHASE and system workload are outside these costs.

Use an existing compatible Release build directory outside the root or a separately authorized build location. Do not rebuild a directory used by another process. The matrix runner never builds anything, changes power settings or opens audio hardware:

```sh
python3 tools/benchmark_profiles.py \
  --executable /path/to/release/marathon_spatial_cost_tests \
  --output /path/to/evidence/cost-matrix.json
```

The default matrix covers four workloads, both block sizes, 16/32/64/96/128 sources, and three repetitions each. It records host CPU/model/memory/OS, git revision and dirty state, executable and HRTF hashes, commands, statuses, raw output and structured measurements. Completed results are flushed after every run. Existing result paths are rejected rather than overwritten. A short pipeline check can use `--sources 16 --repeats 1 --iterations 100`; that is not a representative capacity measurement.

For the actual M3 floor, run on an identified base M3 with a Release build and the real measured HRTF, record power mode/thermal conditions and competing work alongside the report, and repeat on a quiet host. Reject fallback-sphere results when comparing measured-HRTF budgets. Candidate budgets should leave headroom against p99 and worst-case costs, reflect the host's complete audio/game load, and be confirmed with live dropout and listening checks. These tools do not automatically publish budgets or substitute a newer machine for M3 evidence.

Current evidence: The 16-source smoke matrix completed on an M5 for all four workloads and both block sizes. Base M3 validation remains open. Production defaults and existing CTest registration are unchanged.

## Paired reflection cost

Use a clean Release build with the measured HRTF. This comparison renders seeded noise
into memory and alternates the two profiles on consecutive repetitions.

```sh
python3 tools/benchmark_profiles.py --compare-reflections \
  --executable build/marathon_spatial_cost_tests --output build/reflection-cost.json \
  --sources 16 64 --iterations 3000 --repeats 4
```

Each pair shares source positions, noise, twelve tap directions and delays per source,
and listener motion. The octave gains use the original low, middle and high gains at the
eight centre frequencies. The engine handles the first 48 direct voices in both profiles.
Above 48 sources the octave path also reflects shared voices. Compare the 16-source
case for crossover cost and the 64-source case for the cost including 16 extra reflected
sources. The timer excludes control-thread setup and first-use allocation.

`reflection_pairs` reports the octave median divided by the three-band median, signed
octave-minus-three-band median and p99 times, additional reflected sources and the change
in missed deadlines. Inspect each raw run for its absolute deadline count. The comparison
preserves the report and exits unsuccessfully if any median reaches half a block.

A 15 December 2026 smoke check ran two repeats, 100 timed blocks each, at both 128 and
256 frames on a busy arm64 Mac using the measured HRTF. Both profiles met the median
guard with 16 sources. All four 64-source octave runs exceeded it, with median ratios
between 2.13 and 4.57. Both profiles missed deadlines under contention. Recheck on an
idle target before drawing conclusions about capacity. The default renderer is unchanged.
