# Open acoustic benchmark and blind protocol

Build the offline `ms_listening_pack` target and run it into a fresh directory. Then run:

```sh
python3 tools/benchmark_listening.py PACK --output report.json
```

The report checks all eleven library-generated conditions for valid PCM, clipping, silence, duration, non-identical output and recorded loudness matching. It hashes the actual WAV bytes and includes library eval IACC, interaural lag and third-octave coherence. RMS dBFS and peaks are signal descriptors, not perceived loudness or acoustic ear measurements. Coherence is calculated over the entire effect; it is not a tail-only error bound. For room impulse decay, coloration, externalisation cues and localization modeling, use the existing eval API with a true impulse response and document that fixture. Never report effect-envelope decay as room RT60.

The deterministic source recipe, sample rate, room dimensions, processing settings and seed are in `tools/listening_pack.cpp`. Retain the source commit, compiler/build configuration, manifest, metrics and generated hashes with a report. Use matching source samples, geometry, HRTF, propagation assumptions, output channel format, sample rate and processing latency when constructing an adapter for Steam Audio or PHASE. No such parity is claimed by this kit.

Optional `--reference FILE.wav` (repeatable) inventories external renders with SHA-256, frames, RMS and peak; it does not label them equivalent or rank engines. Reference files must be stereo PCM16 at 48 kHz and must be user supplied, licensed for the intended use, and rendered offline without copyrighted music. PHASE remains isolated until personalized spatialization, tracking ownership, reverb ownership and source/bed parity are established. A stereo recording of an unknown live PHASE chain is not an equivalent reference. There are no cross-engine speed measurements or speed claims.

For a blind study, freeze the comparison and hypotheses before recruiting. Match gated integrated loudness to within 0.2 LU without independent limiting; use common peak attenuation. Keep filenames and condition identities hidden; randomize and counterbalance A/B across listeners. Use the same device and comfortable fixed volume within a session; record setup locally. Obtain a verdict before revealing, provide ties and uncertainty, and allow breaks. Use held-out sounds for HRTF follow-up and multiple trials/listener; do not treat repeated trials as independent people. Publish all exclusions, participant count, ties, uncertainty, confidence intervals and the exact source/metric versions. No listening-quality claim is supported by a successful software check alone.
