# Listening checks

`ms_listening_pack NEW_DIRECTORY` renders eleven off/on pairs through the public C API, with deterministic synthetic mechanical impacts, rumble and air noise. No music, recordings, device opening or playback is involved. Each is six seconds, stereo PCM16 at 48 kHz. Roughly 29 MB is written, including the [offline comparison scene](BENCHMARK_LISTENING.md). Keep generated media outside tracked source. The destination must not exist; dated or approved evidence is never overwritten.

The generator meters each condition using the library's BS.1770 gated integrated loudness meter, targets -25 LUFS, applies shared peak headroom and remeasures/adjusts the pair until within 0.15 LU. Peak is at most 0.85. This controls level bias; it cannot guarantee equal perceived loudness for every listener. The manifest records final measured LUFS, cues and library version. `metrics.json` records IACC, lag and third-octave coherence from the library's actual eval API, with no listening-quality prediction.

In Studio choose **Listening Checks…**, import the generated folder, and enter a local device/connection/setup label. Verify the system output yourself. Nothing auto-plays. Play A and B explicitly; their assignment is randomized and concealed until you record Prefer A, Prefer B, No difference or Unsure. The panel saves the latest verdict per feature, library version, set of audio files and local device label. It fingerprints the WAVs locally to keep different HRTF or external trials separate. The fingerprints stay on this Mac. A new trial resets playback and randomizes assignment. It never enables defaults. Export writes anonymous JSON locally, omitting device labels, timestamps, file paths and identifiers; it never uploads.

The cue next to each row describes what to hear. Extent compares 0° with 90°; MagLS compares LS with MagLS on a shared ambisonic voice; crosstalk compares bypass with the default assumed stereo plant; virtual bass uses the desktop preset; dynamics uses night mode; equal loudness compares bypass with nominal 83-to-53 phon compensation; the virtualizer receives genuine plain stereo effects, without a preceding binaural render; headphone EQ demonstrates a synthetic -5 dB / 3 kHz / Q1 cut and is **not** a device compensation profile; room floor uses its default; head width compares original sphere with 0.16 m fitting; late field compares the same room network with uncorrelated and HRTF-matched coherence. The sphere is an explicit reproducible reference, not a measured person's HRTF.

Use headphones for headphone rows and a centred desk speaker seat for crosstalk. Repeat virtual bass separately with and without a subwoofer. Disable Bose Immersive Audio/Cinema, OS Spatialize Stereo, and other spatializers; use flat device EQ. Start quietly. The generic canceller assumes its default geometry and cannot prove your physical plant. The pack does not test actual three-channel bass management. Listening verdicts, room geometry, hardware latency and hardware tracking remain human/hardware gates.

## Personalization follow-up

Run `ms_listening_pack NEW_DIRECTORY SELECTED.mshrtf BASELINE.mshrtf` after Find My HRTF. The optional twelfth `hrtf-preference` row renders identical held-out mechanical effects with the selected set versus the baseline; on means selected. Keep set identities hidden from the listener and use **New blind trial** for repeats. The supplied head-width demonstration is not a camera measurement; if available, fit the selected set with a consented one-time measured width before passing its cooked pack. Do not invent measured widths or infer preference from objective metrics.

Anonymous exports support contribution without uploading automatically. The panel retains only the latest verdict; save an export per session to preserve repeated trials. Collect participant consent separately, exclude identifying metadata, and report participant count and fraction preferring selected alongside ties and uncertainty. Real-listener efficacy remains unmeasured until actual trials are collected.

## Count consented HRTF trials

Give the offline summary tool one anonymous Studio export per **independent listener**
from the same protocol, library version and baseline. It resolves the hidden A/B assignment
for each HRTF trial and reports both the share preferring the selected set among all
exports and the share among decisive votes. It reports ties and uncertainty separately.
With no decisive votes the latter fraction is null.

```sh
python3 tools/summarize_preference.py cohort/*.json --output results.json
```

Keep the result outside the input folder. Duplicate file references, mixed versions,
missing follow-ups and malformed assignments are errors. A copied export or repeated
listener cannot be identified reliably from anonymous data. The study organiser must
verify consent, independent participation, the common baseline and exclusions before
reporting any preference rate.
