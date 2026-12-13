#!/usr/bin/env python3
"""Compare two real binaries on the #1891 grid, plus independent frequencies."""
import itertools
import math
import statistics
import subprocess
import sys
import tempfile
import time
from pathlib import Path

GRID = """
define probe(growth, depth, freq, phase, direction) as:
    x is 1.0
    g is 0.001 * direction
    hits is 0
    for i in range of 60:
        x is x + g * (1.0 + depth * (cos of (freq * i + phase)))
        g is g * growth
        if i >= 3 and (diverging of x):
            hits is hits + 1
    return hits

define measure(growth, depth, freq) as:
    total is 0
    for j in range of 16:
        for sign in [-1, 1]:
            total is total + (probe of [growth, depth, freq, j * 0.39269908169872414, sign])
    print of total
"""
BENCH = """
define bench(n) as:
    x is 1.0
    i is 0
    loop while i < n:
        x is x + 1.0 + 0.84 * (cos of (2.0*i))
        word is report of x
        i is i + 1
    return word
print of (bench of 500000)
"""


def main(base, candidate):
    groups = {
        "published": ([.9, .94, .99, .999, 1., 1.001, 1.01, 1.05],
                      [0., .3, .6, .84, .95], [2., math.pi / 2, 1., .3]),
        "additional": ([.88, .96, .985, .997, 1., 1.003, 1.02, 1.08],
                       [.15, .45, .72, .92], [.55, 1.3, 1.8, 2.7]),
    }
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "probe.eigs"

        def run(binary):
            return subprocess.check_output([binary, path], text=True).splitlines()

        worse = 0
        for name, axes in groups.items():
            cases = list(itertools.product(*axes))
            path.write_text(GRID + ''.join(f"measure of [{g}, {m}, {w}]\n" for g, m, w in cases))
            counts = [list(map(int, run(binary))) for binary in (base, candidate)]
            assert all(len(rows) == len(cases) for rows in counts)
            for kind in ("decay", "runaway"):
                pairs = [(a, b) for (g, m, w), a, b in zip(cases, *counts)
                         if (g < 1) == (kind == "decay")]
                losses = sum(b > a if kind == "decay" else b < a for a, b in pairs)
                worse += losses
                print(name, kind, len(pairs), "classes, worse:", losses,
                      "diverging reads:", sum(a for a, b in pairs), "->",
                      sum(b for a, b in pairs), "of", len(pairs)*16*2*57)
        path.write_text(BENCH)
        samples = {base: [], candidate: []}
        for i in range(10):
            for binary in ([base, candidate] if i % 2 else [candidate, base]):
                start = time.perf_counter()
                run(binary)
                samples[binary].append(time.perf_counter() - start)
        for binary, times in samples.items():
            print(binary, "median seconds", statistics.median(times))
        return int(worse != 0)


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:]))
