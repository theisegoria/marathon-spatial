#!/usr/bin/env python3
"""Rebuild data/hrtf/ from the pinned upstream archives, or cook the HRTF selection bank. Explicit maintenance only; builds never
download.

    python3 -I tools/vendor_hrtf.py --cache DIR --cook PATH_TO_marathon_spatial_hrtf_cook [--fetch]
    python3 -I tools/vendor_hrtf.py --bank OUT --cache DIR --cook PATH_TO_marathon_spatial_hrtf_cook
                                    [--catalogue PATH_TO_marathon_spatial_hrtf_catalogue] [--fetch]

The bank (data/hrtf/bank.tsv) is every SADIE II subject the Apache-2.0 record covers. It is cooked on demand into OUT, one .mshrtf per
head plus bank.mshcat (the catalogue a "Find My HRTF" test shortlists from) and LICENSE-SADIE-II.txt. The v0.3.0 bank ships via Git LFS.
To ship it, OUT is data/hrtf/bank: the game finds that directory beside the bundled packs (its resources copy data/hrtf whole), and
Studio's bundle.sh takes its packs. A player's own bank is `hrtf_bank` beside the game's settings. The packs are about 85 MB; the
library's .gitattributes stores them and bank.mshcat through Git LFS wherever they are committed.
Every archive is pinned by URL and SHA-256. Licences were read from the primary sources named in data/hrtf/PROVENANCE.md.
Nothing here accepts a licence that needs an account or a click.
"""
import argparse
import hashlib
import math
import re
import struct
import subprocess
import urllib.request
import wave
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "data" / "hrtf"
ZENODO = "https://zenodo.org/records/12092466/files/"
SETS = [
    {"out": "sadie2_d1_ku100", "archive": "D1_HRIR_SOFA.zip", "url": ZENODO + "D1_HRIR_SOFA.zip?download=1",
     "sha256": "366321fa78f211bacc0ec6bea96701625b196a5db54ec16748b0eab0b9705f75",
     "member": "D1_HRIR_SOFA/D1_48K_24bit_256tap_FIR_SOFA.sofa", "name": "SADIE II D1 Neumann KU 100", "licence": "Apache-2.0, University of York"},
    {"out": "sadie2_d2_kemar", "archive": "D2_HRIR_SOFA.zip", "url": ZENODO + "D2_HRIR_SOFA.zip?download=1",
     "sha256": "2561af2c09688c95f3909303cd2ac51cb8c15abb574903f17f635e1376cbce94",
     "member": "D2_HRIR_SOFA/D2_48K_24bit_256tap_FIR_SOFA.sofa", "name": "SADIE II D2 KEMAR", "licence": "Apache-2.0, University of York"},
    {"out": "sadie2_h3", "archive": "H3_HRIR_SOFA.zip", "url": ZENODO + "H3_HRIR_SOFA.zip?download=1",
     "sha256": "8f0b198245e872458313492879af77d0d3ef937eaedb141a9adbe1e69c26dbda",
     "member": "H3_HRIR_SOFA/H3_48K_24bit_256tap_FIR_SOFA.sofa", "name": "SADIE II H3 human subject", "licence": "Apache-2.0, University of York"},
]
# The record's own licence file (plain Apache-2.0 text), read 28 Nov 2026; it travels with the cooked bank.
SADIE_LICENCE = {"archive": "LICENSE.txt", "url": ZENODO + "LICENSE.txt?download=1",
                 "sha256": "49bbe9114e49214df2ccc324cb3ac8d1d1aa1c3a0947f94c286765e86647b32e"}
MIT = {"out": "mit_kemar", "archive": "mit_kemar_full.zip", "url": "https://sound.media.mit.edu/resources/KEMAR/full.zip",
       "sha256": "3fb533f7af95a6c07944f31a2a1d9dca0c77ab525a44865fc508009efb692ef6",
       "name": "MIT KEMAR normal pinna", "licence": "MIT Media Lab 1994, free with citation"}


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def fetch(entry, cache, allow):
    path = cache / entry["archive"]
    if not path.exists():
        if not allow:
            raise SystemExit(f"missing {path}; pass --fetch to download {entry['url']}")
        urllib.request.urlretrieve(entry["url"], path)
    digest = sha256(path)
    if digest != entry["sha256"]:
        raise SystemExit(f"{path}: sha256 {digest}, pinned {entry['sha256']}")
    return path


def mit_raw(archive, destination):
    """The left-ear measurements of the normal pinna, mirrored for the right ear: the dataset's own 'compact' convention.

    Filenames give elevation and azimuth, clockwise from the front, so the source is to the right for azimuth 0..180.
    """
    pattern = re.compile(r"elev(-?\d+)/L-?\d+e(\d+)a\.wav$")
    left = {}
    with zipfile.ZipFile(archive) as z:
        for name in sorted(z.namelist()):
            m = pattern.search(name)
            if not m:
                continue
            with z.open(name) as member, wave.open(member) as w:
                if (w.getnchannels(), w.getsampwidth(), w.getframerate()) != (1, 2, 44100):
                    raise SystemExit(f"{name}: unexpected format")
                pcm = w.readframes(w.getnframes())
                samples = struct.unpack("<" + "h" * (len(pcm) // 2), pcm)
            key = (int(m.group(1)), int(m.group(2)))
            if key in left:
                raise SystemExit(f"duplicate measurement: {key}")
            left[key] = [s / 32768.0 for s in samples]
    if not left:
        raise SystemExit("archive contains no matching measurements")
    taps = len(next(iter(left.values())))
    if any(len(ir) != taps for ir in left.values()):
        raise SystemExit("measurement tap counts differ")
    azimuths = {}
    for elevation, azimuth in left:
        azimuths.setdefault(elevation, []).append(azimuth)
    directions, samples = [], []
    for (elevation, azimuth), ir in sorted(left.items()):
        mirror = (360 - azimuth) % 360
        if (elevation, mirror) not in left:
            raise SystemExit(f"no mirror for {elevation} {azimuth}")
        a, e = math.radians(azimuth), math.radians(elevation)
        directions += [math.cos(e) * math.sin(a), math.sin(e), -math.cos(e) * math.cos(a)]  # Head frame.
        samples += ir + left[(elevation, mirror)]
    count = len(directions) // 3
    with open(destination, "wb") as f:
        f.write(struct.pack("<IIff", count, taps, 44100.0, 1.4))
        f.write(struct.pack("<" + "f" * len(directions), *directions))
        f.write(struct.pack("<" + "f" * len(samples), *samples))
    return count


def read_bank():
    """The bank's manifest: one head per line, tab separated, '#' lines ignored."""
    columns = ["id", "archive", "member", "sha256", "md5", "directions", "name", "licence"]
    heads = []
    for line in (ROOT / "data" / "hrtf" / "bank.tsv").read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split("\t")
        if len(fields) != len(columns):
            raise SystemExit(f"bank.tsv: {len(fields)} fields in {line!r}")
        heads.append(dict(zip(columns, fields)))
    if len({h["id"] for h in heads}) != len(heads):
        raise SystemExit("bank.tsv: duplicate head id")
    return sorted(heads, key=lambda h: h["id"])


def cook_bank(args):
    """Cooks every head of the bank into args.bank, verifying each archive, then writes the catalogue."""
    args.bank.mkdir(parents=True, exist_ok=True)
    packs = []
    for head in read_bank():
        entry = {"archive": head["archive"], "url": ZENODO + head["archive"] + "?download=1", "sha256": head["sha256"]}
        archive = fetch(entry, args.cache, args.fetch)
        target = args.bank / (head["id"] + ".mshrtf")
        with zipfile.ZipFile(archive) as z:
            sofa = args.cache / Path(head["member"]).name
            sofa.write_bytes(z.read(head["member"]))
        command = [args.cook, "--sofa", sofa, "--out", target, "--name", head["name"], "--licence", head["licence"]]
        if args.radius_fit:
            command.extend(["--radius-fit", args.radius_fit])
        subprocess.run(command, check=True)
        sofa.unlink()
        packs.append(target)
        print(target.name, sha256(target))
    licence = fetch(SADIE_LICENCE, args.cache, args.fetch)
    (args.bank / "LICENSE-SADIE-II.txt").write_bytes(licence.read_bytes())
    if args.catalogue:
        subprocess.run([args.catalogue, "--out", args.bank / "bank.mshcat", *packs], check=True)
        print("bank.mshcat", len(packs), "heads")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--cook", type=Path, required=True)
    parser.add_argument("--fetch", action="store_true")
    parser.add_argument("--bank", type=Path, help="cook the selection bank into this directory instead of rebuilding data/hrtf")
    parser.add_argument("--catalogue", type=Path, help="marathon_spatial_hrtf_catalogue, to write the bank's catalogue")
    parser.add_argument("--radius-fit", choices=("legacy", "robust"), help="optional ITD estimator for a new selection bank")
    args = parser.parse_args()
    if args.radius_fit and not args.bank:
        parser.error("--radius-fit requires --bank OUT")
    if args.radius_fit == "robust" and args.bank.exists() and any(args.bank.iterdir()):
        parser.error("use a fresh output directory for the experimental fit")
    args.cache.mkdir(parents=True, exist_ok=True)
    if args.bank:
        cook_bank(args)
        return
    OUT.mkdir(parents=True, exist_ok=True)
    for entry in SETS:
        archive = fetch(entry, args.cache, args.fetch)
        with zipfile.ZipFile(archive) as z:
            sofa = args.cache / Path(entry["member"]).name
            sofa.write_bytes(z.read(entry["member"]))
        target = OUT / (entry["out"] + ".mshrtf")
        subprocess.run([args.cook, "--sofa", sofa, "--out", target, "--name", entry["name"], "--licence", entry["licence"]], check=True)
        print(target.name, sha256(target))
    archive = fetch(MIT, args.cache, args.fetch)
    raw = args.cache / "mit_kemar.rawhrir"
    print("mit directions", mit_raw(archive, raw))
    target = OUT / (MIT["out"] + ".mshrtf")
    subprocess.run([args.cook, "--raw", raw, "--out", target, "--name", MIT["name"], "--licence", MIT["licence"]], check=True)
    print(target.name, sha256(target))


if __name__ == "__main__":
    main()
