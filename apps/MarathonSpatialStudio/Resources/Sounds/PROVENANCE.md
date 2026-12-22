# Interface sounds: provenance

Every cue is made by `apps/MarathonSpatialStudio/Scripts/interface_sounds.py` from arithmetic only: decaying sine waves and filtered noise.
No recording, sample library or machine learning model is involved. The script, its table and these sounds are
dedicated to the public domain under CC0-1.0.

Each file is 48 kHz, mono, 16-bit CAF. To check that the files match the script, run

```sh
python3 apps/MarathonSpatialStudio/Scripts/interface_sounds.py --check
```

| Cue | Length (s) | What it is | SHA-256 |
|---|---|---|---|
| `renderComplete` | 0.870 | Two struck bells rising a major third | `d9a5cdbbd2502c73a6741ed04ff9c7bdfd64102ebb05af61aad041a1d8df29ca` |
| `exportComplete` | 0.710 | A mallet on one small tuned bar | `8c0c8eedfdeb9f6c0db3b001afa38a29a9dc88cf91049c455333d5ebfccc1e9b` |
| `calibrationStepDone` | 0.400 | One short bell tick | `d4968f8484d6ea3808f2aa093fbb44b779bc0a62865464018d5addd701f805ca` |
| `calibrationComplete` | 0.930 | Three struck bells rising in an arpeggio | `a4e2143211327b8c55e44092422186d70c9d912629cf7a6c9334462b9d8ea510` |
| `projectSaved` | 0.270 | One muted marimba tap | `3ab9eac498d286d832fff53ca7e1f79f8bba9698dcd1c3690c1f0d5fc493c14a` |
| `error` | 0.660 | Two muted bells falling a minor third | `25f324d00f8fd3b73bff2768a9b93a66a6068478a4b4fdc4292567757ea62bc8` |
