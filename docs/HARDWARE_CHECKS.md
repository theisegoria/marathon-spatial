# Hardware checks before changing defaults

Run the checks relevant to the proposed change. Use the same scene and a comfortable fixed
volume for each comparison. Record the commit, OS, Mac model, output model, connection,
channel count, sample rate and active effects. Exclude device UIDs, serial numbers, names
of people, room photos and private recordings from published results. No test below has
an automatic playback or capture step in CI.

## Output and listening

| Setup | Check | Evidence to retain |
|---|---|---|
| Third-party headphones, wired then Bluetooth | Disable headphone immersive and cinema modes, select flat EQ and turn off system spatialization. Import the [listening pack](LISTENING_CHECKS.md). Compare each headphone row and check static listening with no fresh motion. | Separate verdicts per connection, motion availability, format, dropouts and any audible coloration. |
| USB desk pair | Set measured seat distance and speaker angles with flat device EQ. Compare the assumed and measured plant, then cancellation off and on. Repeat with toe-in and off-centre seats. | Geometry, calibration state, perceived image position and stability. Report numerical separation only with a calibrated binaural recording. |
| Desk pair with downstream sub | Keep two output channels. Set the speaker or subwoofer crossover externally. Compare bass with and without the sub, holding other settings constant. | Channel map, device crossover and placement, audible overlap, missing bass or distortion. |
| Independent sub | Confirm separate L, R and sub assignments before the [discrete example](../examples/README.md). Test the 80 Hz crossover, then switch to a stereo device. | Measured crossover and routing, full-range stereo fallback, no duplicate low-pass stage. |
| Apple headphones | Compare native and [isolated PHASE](PHASE.md) on one route. Verify which path owns spatialization, motion and the room. | Tracking activity, recenter behaviour, personalization evidence, bass and stream capacity. Leave unsupported observations unknown. |

Use [configured output](OUTPUT.md) for route changes. Switch defaults while playing, change
between 44.1 and 48 kHz, disconnect and reconnect a pinned device, and repeat while stopped.
Check that a stopped session stays stopped and a pinned route never follows another device.
Record generations, service events, conversion latency, silence gaps and audible clicks.
For a separately authorized call-mode check use the headset input, record the actual format
change, and verify the warning clears on return to stereo. The warning does not identify a codec.

## Measuring a Mac speaker model

1. Record the Mac model identifier, speaker configuration, OS, lid angle, listening height,
   distance, azimuth, room, surfaces and output level. Use the built-in profile as a baseline.
2. Use a calibrated measurement microphone and its correction data. Keep sweep levels fixed.
   Measure each main at the centre and nearby positions and repeat on a second setup.
   The Mac microphone is suitable for a functional check only.
3. Save the uncorrected response, level and timing offsets, speaker response used by the
   canceller, low-frequency cutoff and repeatability. Keep room-specific correction separate
   from the model data. Compare the generic and fitted models on positions held out of tuning.
4. Listen with virtual bass disabled and enabled at matched loudness. Record bass extension,
   clipping, unwanted harmonics and uncertain judgments. Only propose model data with the
   measurements and permission to distribute them. Leave other models on the generic preset.

The seat camera is an explicit, one-time position check. Compare its result with measured
distance. Do not derive speaker steering from camera yaw or volume. Head width for HRTF
selection is a separate single-frame action. No camera orientation tracker is enabled.

## Device latency and performance

The optional `marathon_spatial_route_latency` target uses a microphone and plays a chirp
only with `--play`. Review [its arguments](../tools/route_latency.mm) before starting.
Choose the actual input and output, measure transducer-to-microphone distance, and retain
the route label, accepted repeats, median, spread and reported latency for each connection.
If opening the input changes a Bluetooth route, log the changed format separately.

Follow the [base M3 protocol](PERFORMANCE.md) before setting voice budgets or changing
worker scheduling. Keep the same build, scene, HRTF and block size across comparisons.
Check for missed deadlines under load, deterministic output, allocations and workgroup
membership in addition to timing. Record listening approval in a separate change before
enabling any new effect by default.
