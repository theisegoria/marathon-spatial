#!/usr/bin/env python3
"""Validate/hash a listening pack and optional external reference WAVs; never play audio."""
import argparse
import array
import hashlib
import json
import math
from pathlib import Path
import sys
import wave


def inspect(path):
    with wave.open(str(path), "rb") as wav:
        if (wav.getnchannels(), wav.getsampwidth(), wav.getframerate()) != (2, 2, 48000):
            raise ValueError(f"{path.name}: expected stereo PCM16 / 48000 Hz")
        count = wav.getnframes()
        raw = wav.readframes(count)
    if count == 0 or len(raw) != count * 4:
        raise ValueError(f"{path.name}: empty or incomplete WAV")
    values = array.array("h")
    values.frombytes(raw)
    if sys.byteorder != "little":
        values.byteswap()
    rms = math.sqrt(sum(v * v for v in values) / len(values)) / 32768
    peak = max(abs(v) for v in values) / 32768
    if not rms or peak >= 1 or 32767 in values:
        raise ValueError(f"{path.name}: silent or clipped WAV")
    return {"sha256": hashlib.sha256(path.read_bytes()).hexdigest(), "frames": count,
            "sampleRate": 48000, "peak": peak, "rmsDBFS": 20 * math.log10(rms)}


FEATURES = {"extent", "magls", "crosstalk", "virtual-bass", "dynamics", "equal-loudness",
            "virtualizer", "headphone-eq", "room-floor", "head-width", "late-field"}


def scene_info(pack):
    path = pack / "scene.json"
    if not path.exists():
        return None  # Older packs do not include raw exchange files.
    scene = json.loads(path.read_text())
    if (scene["schema"], scene["id"], scene["rate"], scene["frames"], scene["encoding"]) != (
            1, "dry-right-front-v1", 48000, 288000, "float32le"):
        raise ValueError("Invalid exchange scene")
    hashes = {"scene": hashlib.sha256(path.read_bytes()).hexdigest()}
    for key, name, channels in (("source", "source-mono.f32", 1), ("native", "native-stereo.f32", 2)):
        data = (pack / name).read_bytes()
        if scene[key] != name or len(data) != scene["frames"] * channels * 4:
            raise ValueError("Invalid exchange format")
        hashes[key] = hashlib.sha256(data).hexdigest()
    return {"scene": scene, "sha256": hashes}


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
    if not FEATURES.issubset(ids):
        raise ValueError("Missing feature pairs")
    metrics = json.loads((args.pack / "metrics.json").read_text())
    if [m["id"] for m in metrics] != [r["pair"] for r in records]:
        raise ValueError("Metrics do not match pack")
    for m in metrics:
        if len(m["conditions"]) != 2:
            raise ValueError("Incomplete metrics")
        for c in m["conditions"]:
            if not (abs(c["iacc"]) <= 1.00001 and abs(c["lagSeconds"]) <= .00101 and 0 < c["peak"] <= .851
                    and c["coherence"] and all(100 <= hz <= 8001 and abs(co) <= 1.00001 for hz, co in c["coherence"])):
                raise ValueError("Invalid acoustic metrics")
    exchange = scene_info(args.pack)
    if "renderer-comparison" in ids and not exchange:
        raise ValueError("External comparison is missing its scene")
    report = {"schema": 1, "libraryVersion": manifest["libraryVersion"], "pairs": records,
              "acousticMetrics": metrics, "exchange": exchange,
              "externalReferences": [inspect(p) for p in args.reference],
              "externalParity": "unverified; PHASE isolated until scene and output parity is demonstrated",
              "speedComparison": "not measured; no cross-engine speed claims"}
    with args.output.open("x") as f:
        json.dump(report, f, indent=2, allow_nan=False)
    print(f"Validated {len(records)} pairs; wrote {args.output}")


if __name__ == "__main__":
    main()
