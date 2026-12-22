#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Benjamin Haire
# SPDX-License-Identifier: CC0-1.0
"""Make the app's interface sounds from arithmetic alone.

    python3 interface_sounds.py            write every cue and its PROVENANCE.md
    python3 interface_sounds.py --check    rebuild in memory and fail if any file differs

The cues are described in interface_sounds.json beside this script. No recording, sample library or machine
learning model is involved. This script, its table and the sounds it writes are dedicated to the public domain
under CC0-1.0. It needs only the Python standard library, and it never plays anything.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import struct
import sys

RATE = 48000
CEILING = 10 ** (-3.5 / 20)  # Highest sample value. True peaks stay below -3 dB.
FADE = 384  # The last 8 ms run down to silence, so no cue ends in a click.

# Struck materials: (frequency ratio, level, seconds to fall by 60 dB) per mode, then how long the contact
# lasts (ms), how loud its noise is and how bright (Hz). Ratios follow bars, shells and plates loosely; the
# decays are short because these are interface cues and not instruments.
MATERIALS = {
    "bell": ([(1, 1, .75), (2.0, .42, .52), (2.99, .22, .34), (4.07, .1, .2), (5.21, .05, .12)], 1.6, .05, 5200),
    "bar": ([(1, 1, .6), (2.756, .3, .26), (5.404, .1, .12)], 1.4, .06, 4800),
    "marimba": ([(1, 1, .3), (3.98, .16, .09), (9.6, .04, .04)], 2.4, .08, 2600),
    "glass": ([(1, 1, .62), (2.32, .34, .4), (4.25, .14, .22), (6.63, .05, .12)], 1.2, .05, 6000),
    "ceramic": ([(1, 1, .3), (1.83, .5, .2), (2.74, .28, .13), (3.91, .12, .08)], 1.0, .1, 5600),
    "stone": ([(1, 1, .11), (1.58, .6, .08), (2.24, .32, .055), (2.92, .16, .04)], 1.3, .22, 3400),
    "wood": ([(1, 1, .13), (2.57, .34, .065), (4.97, .1, .035)], 2.0, .14, 2400),
    "felt": ([(1, 1, .15), (1.52, .4, .09), (2.3, .12, .05)], 4.5, .16, 1100),
    "rubber": ([(1, 1, .08), (1.71, .45, .055), (2.65, .2, .035)], 1.8, .3, 2600),
}


class Noise:
    """A fixed xorshift generator, so output never depends on the Python version."""

    def __init__(self, label: str) -> None:
        self.state = int.from_bytes(hashlib.sha256(label.encode()).digest()[:4], "big") or 1

    def next(self) -> float:
        self.state ^= (self.state << 13) & 0xFFFFFFFF
        self.state ^= self.state >> 17
        self.state ^= (self.state << 5) & 0xFFFFFFFF
        return self.state / 0x7FFFFFFF - 1.0


def strike(out: list[float], noise: Noise, *, on: str, hz: float, at: float = 0, gain: float = 1, ring: float = 1) -> None:
    """One tap on a material: decaying sine modes and a short burst of filtered contact noise."""
    modes, contact_ms, contact_level, bright = MATERIALS[on]
    start = round(at * RATE)
    attack = max(1, round(contact_ms * RATE / 1000))
    for ratio, level, fall in modes:
        step = 2 * math.pi * hz * ratio / RATE
        if step >= math.pi * .9:
            continue
        decay = -math.log(1000) / (fall * ring * RATE)
        for i in range(start, len(out)):
            t = i - start
            envelope = math.exp(decay * t)
            if envelope < 1e-5:
                break
            if t < attack:
                envelope *= .5 - .5 * math.cos(math.pi * t / attack)
            out[i] += gain * level * envelope * math.sin(step * t)
    smooth, low, drop = 1 - math.exp(-2 * math.pi * bright / RATE), 0.0, 0.0
    for i in range(start, min(len(out), start + attack * 8)):
        t = i - start
        low += smooth * (noise.next() - low)
        drop += .02 * (low - drop)
        out[i] += gain * contact_level * 4 * (low - drop) * math.exp(-t / (attack * 1.5)) * min(1, (t + 1) / (attack * .5))


def swish(out: list[float], noise: Noise, *, low: float, high: float, at: float = 0, last: float, gain: float = 1,
          peak: float = .35, width: float = .8) -> None:
    """A stroke of cloth or a brush: noise through a band-pass whose centre moves from `low` to `high` Hz.

    A second, gentle low-pass follows the centre, which keeps the stroke soft instead of hissy.
    """
    start, count = round(at * RATE), round(last * RATE)
    band = level = soft = 0.0
    for t in range(min(count, len(out) - start)):
        x = t / count
        centre = low * (high / low) ** x
        f = 2 * math.sin(math.pi * centre / RATE)
        level += f * band
        band += f * (noise.next() - level - width * band)
        envelope = math.sin(.5 * math.pi * x / peak) ** 2 if x < peak else math.cos(.5 * math.pi * (x - peak) / (1 - peak)) ** 2
        soft += (1 - math.exp(-2 * math.pi * 1.4 * centre / RATE)) * (band - soft)
        out[start + t] += gain * soft * envelope


VOICES = {"strike": strike, "swish": swish}


def loudest(samples: list[float]) -> float:
    """RMS of the loudest 50 ms, which tracks how loud a short cue seems better than its average does."""
    window = min(len(samples), RATE // 20)
    total = best = sum(v * v for v in samples[:window])
    for i in range(window, len(samples)):
        total += samples[i] * samples[i] - samples[i - window] * samples[i - window]
        best = max(best, total)
    return math.sqrt(best / window)


def render(name: str, cue: dict) -> bytes:
    out, noise = [0.0] * cue["frames"], Noise(name)
    for voice in cue["voices"]:
        settings = dict(voice)
        VOICES[settings.pop("voice")](out, noise, **settings)
    for i in range(FADE):
        out[-1 - i] *= .5 - .5 * math.cos(math.pi * i / FADE)
    scale = min(10 ** (cue["level"] / 20) / loudest(out), CEILING / max(abs(v) for v in out))
    return b"".join(struct.pack("<h", round(v * scale * 32767)) for v in out)


def caf(pcm: bytes) -> bytes:
    """A Core Audio file: 48 kHz, one channel, 16-bit little-endian integers."""
    description = struct.pack(">d4sIIIII", RATE, b"lpcm", 2, 2, 1, 1, 16)
    return (struct.pack(">4sHH", b"caff", 1, 0) + struct.pack(">4sq", b"desc", len(description)) + description
            + struct.pack(">4sqI", b"data", len(pcm) + 4, 0) + pcm)


def provenance(command: str, names: list[str], cues: dict, files: dict[str, bytes]) -> str:
    rows = [f"| `{name}` | {cues[name]['frames'] / RATE:.3f} | {cues[name]['about']} | "
            f"`{hashlib.sha256(files[name]).hexdigest()}` |" for name in names]
    return "\n".join([
        "# Interface sounds: provenance", "",
        f"Every cue is made by `{command}` from arithmetic only: decaying sine waves and filtered noise.",
        "No recording, sample library or machine learning model is involved. The script, its table and these sounds are",
        "dedicated to the public domain under CC0-1.0.", "",
        "Each file is 48 kHz, mono, 16-bit CAF. To check that the files match the script, run", "",
        "```sh", f"python3 {command} --check", "```", "",
        "| Cue | Length (s) | What it is | SHA-256 |", "|---|---|---|---|", *rows, ""])


def main() -> int:
    parser = argparse.ArgumentParser(description="Make the app's interface sounds from arithmetic alone.")
    parser.add_argument("--check", action="store_true", help="compare the files on disk with a fresh render")
    arguments = parser.parse_args()
    here = Path(__file__).resolve()
    table = json.loads(here.with_suffix(".json").read_text())
    root = here.parents[len(Path(table["script"]).parts) - 1]
    cues = table["cues"]
    files = {name: caf(render(name, cue)) for name, cue in cues.items()}
    wrong = []
    for folder, names in table["folders"].items():
        expected = {f"{name}.caf": files[name] for name in names}
        expected["PROVENANCE.md"] = provenance(table["script"], names, cues, files).encode()
        target = root / folder
        for name, data in expected.items():
            if arguments.check:
                if not (target / name).is_file() or (target / name).read_bytes() != data:
                    wrong.append(f"{folder}/{name} differs from the script")
            else:
                (target / name).write_bytes(data)
        wrong += [f"{folder}/{p.name} is not made by the script" for p in sorted(target.iterdir())
                  if p.suffix in {".caf", ".wav", ".aif", ".aiff", ".mp3", ".m4a"} and p.name not in expected]
    for line in wrong:
        print(line, file=sys.stderr)
    if not wrong:
        print(f"{len(files)} cues {'match' if arguments.check else 'written'}")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
