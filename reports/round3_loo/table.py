"""Recompute the Round 3 table offline from readings.tsv and the reveal tag."""
from array import array
import csv
from fractions import Fraction
from functools import lru_cache
import hashlib
import json
from pathlib import Path
from random import Random
import subprocess

HERE = Path(__file__).resolve().parent
PREDS = ("converged", "stable", "improving")
OMIT = {"O1": "O1", "Scale": "R3", "Conservative": "R3", "Integer": "INT", "O2": "O2"}


def load():
    seals = (HERE / "SHA256SUMS").read_text().splitlines()
    if [line.split()[1] for line in seals] != ["manifest.json", "readings.tsv", "capture.py"]:
        raise ValueError("incomplete seals")
    for line in seals:
        digest, filename = line.split()
        if hashlib.sha256((HERE / filename).read_bytes()).hexdigest() != digest:
            raise ValueError(filename)
    data = subprocess.check_output(["git", "show", "phase2-r3-reveal:reveal-r3/result/H1/labels.json"])
    manifest = json.loads((HERE / "manifest.json").read_text())
    if hashlib.sha256(data).hexdigest() != manifest["set"]["labels.json"]:
        raise ValueError("label digest")
    labels = json.loads(data)
    readings = {arm: {} for arm in manifest["arms"]}
    if set(readings) != {"INC", "R3", "O1", "INT", "O2"}:
        raise ValueError("build roster")
    with (HERE / "readings.tsv").open() as f:
        for row in csv.DictReader(f, delimiter="\t"):
            arm = readings[row["arm"]]
            key = row["row"] + "@" + row["checkpoint"]
            predicates = labels[key].keys() - {"has_limit"}
            if key in arm or any(row[p] not in ("0", "1") for p in predicates):
                raise ValueError(row)
            arm[key] = {p: row[p] == "1" for p in predicates}
    for arm, got in readings.items():
        want = {k for k in labels if arm != "INC" or not k.startswith("f14_7@")}
        if got.keys() != want or len(want) != (735 if arm == "INC" else 738):
            raise ValueError(arm)
    # Check every INC and R3 cell, even when a pair of errors would cancel in BA.
    old = json.loads(subprocess.check_output(
        ["git", "show", "phase2-r3-reveal:reveal-r3/result/H1-population.json"]))
    expected = {tuple(x) for x in old["disagreements"] if x[0] in ("INC", "R3")}
    actual = set()
    for name in ("INC", "R3"):
        for key, values in readings[name].items():
            rid, at = key.split("@")
            for pred, value in values.items():
                truth = labels[key][pred][1]
                if value != truth:
                    actual.add((name, rid, int(at), pred, truth, value))
    if actual != expected:
        raise ValueError("INC or R3 changed relative to the reveal")
    return labels, readings


@lru_cache(None)
def draws(ids):
    seed = 1758 if len(ids) == 246 else "1758/" + ",".join(ids)
    rng = Random(seed)
    return [array("B", (rng.randrange(len(ids)) for _ in ids)) for _ in range(10000)]


@lru_cache(None)
def estimate(ids, counts):
    def score(indices):
        tp = tn = pos = neg = 0
        for i in indices:
            a, b, c, d = counts[i]
            tp += a
            tn += b
            pos += c
            neg += d
        if pos and neg:
            return (Fraction(tp, pos) + Fraction(tn, neg)) / 2

    point = score(range(len(ids)))
    sample = sorted(float(x) for draw in draws(ids) if (x := score(draw)) is not None)

    def quantile(q):
        i, part = divmod(q * (len(sample) - 1), 1)
        i = int(i)
        return sample[i] + part * (sample[i+1] - sample[i])

    return point, f"{float(point):.4f} [{quantile(.025):.4f}, {quantile(.975):.4f}]"


def column(labels, readings, pred, keys):
    totals = {}
    for key in keys:
        row = totals.setdefault(key.split("@")[0], [0, 0, 0, 0])
        truth = labels[key][pred][1]
        row[2 if truth else 3] += 1
        if readings[key][pred] == truth:
            row[0 if truth else 1] += 1
    ids = tuple(sorted(totals))
    return estimate(ids, tuple(tuple(totals[k]) for k in ids))


def main():
    labels, raw = load()
    for common in (True, False):
        print("Shared (735)" if common else "Native (INC 735, others 738)")
        print()
        print("| Build | " + " | ".join(PREDS) + " |")
        print("| --- | --- | --- | --- |")
        points = {}
        for label, name in {"INC": "INC", "R3": "R3", **OMIT}.items():
            keys = raw["INC"] if common else raw[name]
            cols = [column(labels, raw[name], p, keys) for p in PREDS]
            points[label] = [v for v, _ in cols]
            print("|", label, "|", " | ".join(cell for _, cell in cols), "|")
        if common:
            residual = [a-b for a, b in zip(points["R3"], points["INC"])]
            for label in OMIT:
                effect = [a-b for a, b in zip(points["R3"], points[label])]
                residual = [a-b for a, b in zip(residual, effect)]
                print("| Effect of", label, "|", " | ".join(f"{float(v):.4f}" for v in effect), "|")
            print("| Residual |", " | ".join(f"{float(v):.4f}" for v in residual), "|")
        print()


if __name__ == "__main__":
    main()
