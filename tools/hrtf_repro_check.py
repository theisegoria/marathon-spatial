#!/usr/bin/env python3
"""Compare independent cooker builds and direction permutations using a tiny synthetic HRIR fixture."""
import argparse
import hashlib
import json
import math
from pathlib import Path
import platform
import struct
import subprocess
import tempfile


def fixture(path, reverse=False):
    rows = []
    for i in range(32):
        y = 1 - 2 * (i + .5) / 32
        angle = i * math.pi * (3 - math.sqrt(5))
        radius = math.sqrt(1 - y*y)
        direction = (radius * math.cos(angle), y, radius * math.sin(angle))
        response = []
        for ear in range(2):
            delay = 7 + int(4 * (1 + direction[0] * (1 if ear else -1)))
            response.extend((.7 if n == delay else .13 if n == delay + 5 else 0) for n in range(64))
        rows.append((direction, response))
    if reverse:
        rows.reverse()
    values = [v for direction, _ in rows for v in direction] + [v for _, response in rows for v in response]
    path.write_bytes(struct.pack('<IIff', 32, 64, 44100, 1.4) + struct.pack('<' + 'f'*len(values), *values))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('cook_a', type=Path)
    parser.add_argument('cook_b', type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    if args.cook_a.resolve() == args.cook_b.resolve():
        raise ValueError('Pass independently compiled executables, not the same path')
    hashes = []
    with tempfile.TemporaryDirectory(prefix='hrtf-repro-') as tmp:
        tmp = Path(tmp)
        for build, cook in enumerate((args.cook_a, args.cook_b)):
            for reverse in (False, True):
                raw, packed = tmp / 'fixture.rawhrir', tmp / 'fixture.mshrtf'
                fixture(raw, reverse)
                subprocess.run([str(cook.resolve()), '--raw', str(raw), '--out', str(packed), '--name', 'Synthetic reproducibility fixture', '--licence', 'CC0', '--taps', '64'], check=True, stdout=subprocess.PIPE)
                data = packed.read_bytes()
                if data[:8] != b'MSHRTF1\n':
                    raise ValueError('Pack format changed')
                hashes.append({'build': build, 'reversed': reverse, 'sha256': hashlib.sha256(data).hexdigest(), 'bytes': len(data)})
    passed = len({h['sha256'] for h in hashes}) == 1
    report = {'passed': passed, 'platform': platform.platform(), 'machine': platform.machine(),
              'scope': 'two compiler builds and permuted synthetic raw input; pinned compiler, optimization and host math library; not cross-OS proof',
              'executables': [hashlib.sha256(p.read_bytes()).hexdigest() for p in (args.cook_a, args.cook_b)], 'packs': hashes}
    with args.output.open('x') as output:
        json.dump(report, output, indent=2)
    if not passed:
        raise SystemExit('Cook bytes differ; see report')
    print('PASS: four cooked packs are byte-identical')


if __name__ == '__main__':
    main()
