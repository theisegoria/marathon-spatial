#!/usr/bin/env python3
"""Count blind HRTF follow-ups locally. Supply one consented Studio export per independent listener."""
import argparse
import json
from pathlib import Path
import re


def summarize(files):
    seen, versions = set(), set()
    counts = {"selected": 0, "baseline": 0, "noDifference": 0, "unsure": 0}
    for path in files:
        info = path.stat()
        key = (info.st_dev, info.st_ino)
        if key in seen:
            raise ValueError("Repeated file. Use one independent verdict per listener.")
        seen.add(key)
        export = json.loads(path.read_text())
        if (set(export) != {"schema", "libraryVersion", "results"} or export["schema"] != 1
                or not re.fullmatch(r"[0-9]+\.[0-9]+\.[0-9]+", export["libraryVersion"])):
            raise ValueError("Expected anonymous Studio export schema 1")
        versions.add(export["libraryVersion"])
        trials = [v for v in export["results"] if v["pair"] == "hrtf-preference"]
        if len(trials) != 1 or type(trials[0]["aIsOn"]) is not bool:
            raise ValueError("Expected exactly one randomized HRTF follow-up in each export")
        trial = trials[0]
        verdict = trial["verdict"]
        if verdict in ("preferA", "preferB"):
            selected = (verdict == "preferA") == trial["aIsOn"]
            counts["selected" if selected else "baseline"] += 1
        elif verdict in ("noDifference", "unsure"):
            counts[verdict] += 1
        else:
            raise ValueError("Unknown verdict")
    if len(versions) != 1:
        raise ValueError("Use one nonempty cohort from a single version")
    n = sum(counts.values())
    decisive = counts["selected"] + counts["baseline"]
    return {"schema": 1, "libraryVersion": versions.pop(), "exports": n, "counts": counts,
            "selectedFractionAll": counts["selected"] / n,
            "selectedFractionDecisive": counts["selected"] / decisive if decisive else None,
            "scope": "One export per participant assumed. Independence, consent and matched conditions require study records."}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", type=Path, nargs="+")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    report = summarize(args.files)
    with args.output.open("x") as f:
        json.dump(report, f, indent=2)
        f.write("\n")
