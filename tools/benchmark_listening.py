#!/usr/bin/env python3
"""Validate/hash a listening pack and optional external reference WAVs; never play audio."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import wave


def inspect(path):
    with wave.open(str(path), "rb") as wav:
        if (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) != (2, 2, 48000):
            raise ValueError(f"{path.name}: expected stereo PCM16 / 48000 Hz")
        count = wav.getnframes()
        raw = wav.readframes(count)
    if count == 0 or len(raw) != count * 4:
        raise ValueError(f"{path.name}: empty or incomplete WAV")
    values = struct.unpack("<" + "h" * (len(raw) // 2), raw)
    rms = math.sqrt(sum(v * v for v in values) / len(values)) / 32768
    peak = max(abs(v) for v in values) / 32768
    if not rms or peak >= 1:
        raise ValueError(f"{path.name}: silent or clipped WAV")
    return {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "frames": count,
            "sampleRate": 48000, "peak": peak, "rmsDBFS": 20 * math.log10(rms)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pack", type=Path)
    parser.add_argument("--reference", action="append", type=Path, default=[],
                        help="Optional external stereo PCM16 48 kHz rendering; descriptive only, parity unverified")
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    manifest = json.loads((args.pack / "manifest.json").read_text())
    if manifest["schema"] != 1 or len(manifest["pairs"]) < 11:
        raise ValueError("Expected schema 1 and all eleven feature pairs")
    records = []
    ids = set()
    for pair in manifest["pairs"]:
        if pair["id"] in ids:
            raise ValueError("Duplicate pair")
        ids.add(pair["id"])
        if not all(math.isfinite(pair[k]) for k in ("offLUFS", "onLUFS")) or abs(pair["offLUFS"] - pair["onLUFS"]) > .2:
            raise ValueError("Loudness match failed")
        conditions = []
        for condition in ("off", "on"):
            path = (args.pack / pair[condition]).resolve()
            if path.parent != args.pack.resolve():
                raise ValueError("Pack path escapes directory")
            conditions.append(inspect(path))
        if conditions[0]["frames"] != conditions[1]["frames"]:
            raise ValueError("Duration mismatch")
        if conditions[0]["sha256"] == conditions[1]["sha256"]:
            raise ValueError(f"{pair['id']}: identical conditions")
        records.append({"pair": pair["id"], "conditions": conditions})
    report = {"schema": 1, "libraryVersion": manifest["libraryVersion"], "pairs": records,
              "acousticMetrics": json.loads((args.pack / "metrics.json").read_text()),
              "externalReferences": [inspect(p) for p in args.reference],
              "externalParity": "unverified; PHASE isolated until scene and output parity is demonstrated",
              "speedComparison": "not measured; no cross-engine speed claims"}
    with args.output.open("x") as f:
        json.dump(report, f, indent=2, allow_nan=False)
    print(f"Validated {len(records)} pairs; wrote {args.output}")


if __name__ == "__main__":
    main()
