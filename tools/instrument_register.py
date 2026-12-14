#!/usr/bin/env python3
"""Audit the instrument register's table shapes and quantitative evidence columns."""

import argparse
import re
import sys
from pathlib import Path


REGISTER = Path(__file__).resolve().parents[1] / "docs/internals/INSTRUMENTS.md"
BENCHMARK = "| `bench/run_bench.sh` |"


def audit(lines):
    errors = []
    quantitative = False
    for number, line in enumerate(lines, 1):
        if line.startswith("## "):
            quantitative = line == "## Observer and benchmark devices"
        if not line.startswith("|"):
            continue
        fields = line.split("|")
        expected = 11 if quantitative else 10
        if len(fields) != expected or fields[-1].strip():
            errors.append(f"line {number}: malformed table row (expected {expected - 2} cells)")
            continue
        if quantitative and line.startswith("| `"):
            device = fields[1].strip()
            if "UNMEASURED" not in fields[5] and not re.search(r"A/A.*plant", fields[5]):
                errors.append(f"line {number}: {device} needs UNMEASURED or an A/A floor and plant")
            if not re.search(r"plants:|no plants", fields[6]):
                errors.append(f"line {number}: {device} missing plant coverage")
    return errors


def selftest(lines):
    sites = [i for i, line in enumerate(lines) if line.startswith(BENCHMARK)]
    if len(sites) != 1:
        sys.exit(f"register self-test: expected one benchmark row, found {len(sites)}")
    site = sites[0]
    cells = lines[site].split("|")
    missing_coverage = cells.copy()
    missing_coverage[6] = " throwing-workload self-test, after a clean control "
    missing_cell = cells.copy()
    del missing_cell[6]
    for name, planted, diagnostic in (
        ("missing plant coverage", missing_coverage, "`bench/run_bench.sh` missing plant coverage"),
        ("missing table cell", missing_cell, "malformed table row (expected 9 cells)"),
    ):
        copy = lines.copy()
        copy[site] = "|".join(planted)
        errors = audit(copy)
        if errors != [f"line {site + 1}: {diagnostic}"]:
            sys.exit(f"register self-test: {name} produced {errors!r}")
        print(f"PASS: {name} rejected")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    lines = REGISTER.read_text(encoding="utf-8").splitlines()
    errors = audit(lines)
    if errors:
        sys.exit("\n".join(errors))
    print("PASS: instrument register audits")
    if args.selftest:
        selftest(lines)


if __name__ == "__main__":
    main()
