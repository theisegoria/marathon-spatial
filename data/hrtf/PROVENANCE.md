# HRTF sets

Each `.mshrtf` pack is a cooked derivative, not the upstream file: responses are split into minimum-phase filters and
onset delays, resampled to 48 kHz where needed, diffuse-field equalised with the bass extended below 150 Hz, and truncated
to 256 taps. `tools/vendor_hrtf.py` rebuilds them from the archives below, verifying each SHA-256 before use.

Cooked on 2026-11-02 with `tools/hrtf_cook.cpp` at the state of this directory.

| Pack | SHA-256 of pack | Directions | Source set |
|---|---|---|---|
| `sadie2_d1_ku100.mshrtf` | `2622be0a6dd6494dc409e69c0cdc04efa0e8426e955dd47fa29b6214adcc0174` | 8802 | SADIE II D1, Neumann KU 100 dummy head |
| `sadie2_d2_kemar.mshrtf` | `8103e6c34e7e1cd3367f875c39068254df48afcb0df9eaf30d8e3c482ac7228c` | 8802 | SADIE II D2, KEMAR dummy head |
| `sadie2_h3.mshrtf` | `7729537b18a76722763699abac8b5801b51a23bc6eb576ee6f2cf984db6e1d4b` | 2818 | SADIE II H3, human subject |
| `mit_kemar.mshrtf` | `5f653704320f75a586ed5113b6376266c3c7323228a1ddef90e9b84ccda702c5` | 710 | MIT KEMAR, normal pinna, left ear mirrored |

## SADIE II Database

- **Publisher:** The Audio Lab, University of York, UK.
- **Record:** <https://zenodo.org/records/12092466>, DOI 10.5281/zenodo.12092466, version 2-2. Project page:
  <https://www.york.ac.uk/sadie-project/database.html>.
- **Licence, read 2026-11-02 at both locations:** Apache-2.0. The Zenodo record lists `apache2.0`, and the project page
  states "Copyright 2018, University of York. Licensed under the Apache License, Version 2.0". No account or click needed.
- **Required notice:** the project's notice, "This product includes data developed at The Audio Lab, University of York,
  UK (Cal Armstrong, Lewis Thresh, Gavin Kearney) as part of the SADIE Project", is reproduced in the library's `NOTICE`,
  as Apache-2.0 section 4 requires. The cooked files are modified from the originals, as described above.
- **Reference:** C. Armstrong, L. Thresh, D. Murphy, G. Kearney, "A Perceptual Evaluation of Individual and Non-Individual
  HRTFs: A Case Study of the SADIE II Database", Applied Sciences 8(11), 2018.

| Archive | Member used | SHA-256 of archive | MD5 published by Zenodo |
|---|---|---|---|
| `D1_HRIR_SOFA.zip` | `D1_48K_24bit_256tap_FIR_SOFA.sofa` | `366321fa78f211bacc0ec6bea96701625b196a5db54ec16748b0eab0b9705f75` | `4850c1eb8e63e2d4f605edcdb4d5c883` |
| `D2_HRIR_SOFA.zip` | `D2_48K_24bit_256tap_FIR_SOFA.sofa` | `2561af2c09688c95f3909303cd2ac51cb8c15abb574903f17f635e1376cbce94` | `f555491d1b6b1a108bb4d26b63ad84a4` |
| `H3_HRIR_SOFA.zip` | `H3_48K_24bit_256tap_FIR_SOFA.sofa` | `8f0b198245e872458313492879af77d0d3ef937eaedb141a9adbe1e69c26dbda` | `145826ddba3db973bec5340322b27909` |

## Selection bank (frontier B1): every human subject of SADIE II

The bank is the 18 human subjects of the same record, H3 to H20, for the "Find My HRTF" test to choose from (the two dummy heads,
D1 and D2, are the bundled packs above; the list H3 to H20 was taken from the record on 2026-11-28 and not re-read since). `bank.tsv` lists each head's archive, the member cooked
(48 kHz, 24-bit, 256 taps), the archive's SHA-256 and Zenodo's MD5. `tools/vendor_hrtf.py --bank OUT` verifies each archive and cooks
`OUT/<id>.mshrtf`, `OUT/bank.mshcat` (the catalogue the test shortlists from) and `OUT/LICENSE-SADIE-II.txt`. Since v0.3.0 the 18 packs and catalogue ship in `data/hrtf/bank/` through Git LFS. Run `git lfs pull` before testing the bank.

- **Archives checked on 2026-11-30:** all 18 archives downloaded on 2026-11-28 from
  `https://zenodo.org/records/12092466/files/<archive>?download=1` match `bank.tsv` (SHA-256 and Zenodo's MD5).
- **Licence, read on 2026-11-30 from the dataset's own files, not assumed:**
  - the record's `LICENSE.txt` (SHA-256 `49bbe9114e49214df2ccc324cb3ac8d1d1aa1c3a0947f94c286765e86647b32e`) is the Apache License,
    Version 2.0, unmodified;
  - the SOFA file cooked from each of the 18 archives carries its own `License` attribute, which reads "Copyright 2018, University of
    York, Licensed under the Apache License, Version 2.0 (the "License"); you may not use this file except in compliance with the
    License. ..." (the standard Apache-2.0 notice), the same text in all 18;
  - the record's `README.pdf` (SHA-256 `0db821ff87d4fc31b604762a63a7e8609760b2b2cab81c462eab5fbc61f7e3b0`) lists the changes of versions 2-1 and 2-2 (azimuth values corrected, the D2
    archive corrected) and adds no terms.
  The notice Apache-2.0 section 4 asks for is the one already in the library's `NOTICE`; the cooked packs are modified as described at
  the top of this file, and `LICENSE-SADIE-II.txt` travels with a cooked bank.
- **Reference rebuild on 2026-12-15.** All 18 freshly fetched archives matched the SHA-256 pins. Two pinned
  Release builds of the reference cooker produced identical packs and catalogues. See the
  [rebuild instructions and checksums](../../docs/HRTF_REPRODUCIBILITY.md). The LFS assets remain unchanged.
- **Historical cook differences.** Three cooks of H3 with one build of `tools/hrtf_cook.cpp`
  gave the same bytes; the cook of 2026-11-28 and the cook of 2026-11-30 (different builds) differ in rounding only (H3: largest
  difference 3.6e-7 of a filter coefficient near 1, relative RMS 2.9e-9), and the bundled `sadie2_h3.mshrtf` of 2026-11-02 differs from
  the 2026-11-30 cook in 482 of 1,456,908 values by at most 7.5e-9. So a pack's SHA-256 identifies one cook, not the head: the archives'
  hashes above are the pin, and a shipped bank is pinned by the hashes of the packs as committed. The cook of 2026-11-30
  (`tools/hrtf_cook.cpp` at this directory's state, RelWithDebInfo, AppleClang 21):

| Pack | SHA-256 of pack (cook of 2026-11-30) |
|---|---|
| `sadie2_h3.mshrtf` | `ade61f74377aff344167d5117fce528675f3797345554e955f303187b3e3290a` |
| `sadie2_h4.mshrtf` | `f388a7b2d8ab8e7138c3d1245780cfbe5254b2817924401f331b0b7972e91d05` |
| `sadie2_h5.mshrtf` | `3afb76285e6e75532191ec4705eda3308c958a05cccaed727df78cb74078d742` |
| `sadie2_h6.mshrtf` | `ee558458b18faf837a3d8991ef6d42ace3605e06dcb685fdcd491d84a1f15bfe` |
| `sadie2_h7.mshrtf` | `d0ea5584c949369f24a3159233cc924c97bfc6fd3b550905e2b98a436c1622b5` |
| `sadie2_h8.mshrtf` | `71cd027012eea75554a6db1087185f1fe136335f63a5ef4e0d6b9bbd147b660a` |
| `sadie2_h9.mshrtf` | `973c21685d015c336c7e33259bd42f8f71f87754ec8bfd70dcb10fa9d799b5e0` |
| `sadie2_h10.mshrtf` | `8a5e99998ba1ba9600da64632a624c92ed37f94293f0f382732caabbac0b3825` |
| `sadie2_h11.mshrtf` | `168aca01a4824227d6bfe9087094f423084f1d9bfcceaa055c54d2be30e4b2ee` |
| `sadie2_h12.mshrtf` | `94dc0b82da7e9ccd3625fb6415817dae51e1d220772e44d104d4f6c4f5b4a4bd` |
| `sadie2_h13.mshrtf` | `6e26ac85935a23ff0a051a3ac4f30e65c02e229dd853912cc6361333c977f1db` |
| `sadie2_h14.mshrtf` | `344c95f5ca47b14066e1a529085693bc8d09fb54211e22f5bc643526abf2fbf5` |
| `sadie2_h15.mshrtf` | `1ab82c2f346db937e5060657fdce688f8c555443d61530b1595bea7faa93846a` |
| `sadie2_h16.mshrtf` | `321f93d6a259893f998edd18f86573dadd24b7aaacbed3574baeed218196eb15` |
| `sadie2_h17.mshrtf` | `8b25d6a0fda3244c5bb13c308d069e13db6b0d6867fdef9d40c2087cb84fd59e` |
| `sadie2_h18.mshrtf` | `f77200a4b4af26cdbe9aeaae8ceafb7807d79b4ea312e7507e13c2d1d5b31ecc` |
| `sadie2_h19.mshrtf` | `27165c9a988ad5311e95cf7efe1ebb24baa71a3fa1bab464cc927ab2e6d34c14` |
| `sadie2_h20.mshrtf` | `6d6a9d6bf98467ae9b9fee8f986b1620af2e0221db01afbbd9ff3d8732b3c090` |

## MIT KEMAR

- **Authors:** Bill Gardner and Keith Martin, MIT Media Lab, 1994.
- **Source:** <https://sound.media.mit.edu/resources/KEMAR/full.zip>, SHA-256
  `3fb533f7af95a6c07944f31a2a1d9dca0c77ab525a44865fc508009efb692ef6`.
- **Licence, read 2026-11-02 from the archive's README at <https://sound.media.mit.edu/resources/KEMAR/README>:** "This
  data is Copyright 1994 by the MIT Media Laboratory. It is provided free with no restrictions on use, provided the
  authors are cited when the data is used in any research or commercial application." That is permissive and compatible
  with shipping beside Apache-2.0 code, provided the citation stays with the data.
- **Citation:** W. G. Gardner and K. D. Martin, "HRTF Measurements of a KEMAR Dummy-Head Microphone", MIT Media Lab
  Perceptual Computing Technical Report 280, 1994.
- **Use:** the 710 `L*` files, left ear with the normal pinna. The right ear is the same measurement at the mirrored
  azimuth, as the dataset's own compact form does.

## Not included

The rigid sphere is computed at run time and carries no third-party data.
