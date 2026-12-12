"""Reproduce #2724's paired comparison from a sealed oracle directory."""
import argparse
import csv
from fractions import Fraction
import json
from pathlib import Path
import random
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "observer_oracle"))
import judge
import manual_review

SEED, REPS = 2724, 10_000
NROWS, NCHECKS = 246, 738
FIELDS = ('row', 'at', 'label', 'incumbent', 'candidate')


def measure(directory, incumbent, candidate):
    binaries = {'incumbent': str(incumbent.resolve()), 'candidate': str(candidate.resolve())}
    judge.F.verify_manifest(directory, binaries)
    corpus, labels = judge.load(directory)
    reviewed = manual_review.check_manual_reviews(corpus)
    rows = {r['id']: r for r in corpus['rows']}
    if len(rows) != NROWS or len(corpus['rows']) != NROWS:
        raise ValueError('unexpected population')
    print(f"manual templates checked for {len(reviewed)} rows")
    got, split, skipped, _, _ = judge.run_arms(binaries, rows, SEED)
    if skipped or split:
        raise ValueError(f"skips {skipped}, tier splits {split}")
    for rid in sorted(rows):
        for at in rows[rid]['checkpoints']:
            kind, label, *_ = labels[f"{rid}@{at}"]['converged']
            if kind != 'CONVENTION':
                raise ValueError(f"{rid}@{at} has class {kind}")
            yield rid, at, int(label), *(int(got[a][rid][at, 'converged']) for a in binaries)


def compare(records):
    # Group the three checkpoints together. Each bootstrap draw takes the
    # same rows, with replacement, for both builds, exactly as in judge.py.
    groups = {}
    seen = set()
    for rid, at, label, inc, arm in records:
        if (rid, at) in seen or any(v not in (0, 1) for v in (label, inc, arm)):
            raise ValueError(f"duplicate checkpoint or invalid verdict at {rid}@{at}")
        seen.add((rid, at))
        cells = groups.setdefault(rid, [0] * 8)
        cells[judge.CELL[label, inc]] += 1
        cells[4 + judge.CELL[label, arm]] += 1
    if len(groups) != NROWS or len(seen) != NCHECKS or any(sum(c[:4]) != 3 for c in groups.values()):
        raise ValueError("incomplete comparison")
    rows = [groups[r] for r in sorted(groups)]
    totals = list(map(sum, zip(*rows)))
    inc, arm = judge.exact_ba(totals[:4]), judge.exact_ba(totals[4:])
    rng = random.Random(SEED)
    diffs = []
    for _ in range(REPS):
        counts = list(map(sum, zip(*(rows[rng.randrange(len(rows))] for _ in rows))))
        a, b = judge.ba(counts[:4]), judge.ba(counts[4:])
        if a is not None and b is not None:
            diffs.append(b - a)
    lo, hi = [judge.ci_bound(judge.pct(diffs, q)) for q in (0.025, 0.975)]
    return dict(incumbent=totals[:4], candidate=totals[4:], incumbent_ba=float(inc), candidate_ba=float(arm),
                delta=float(arm - inc), ci=[float(lo), float(hi)], undefined=REPS - len(diffs),
                clears_margin=arm - inc >= Fraction(1, 20) and lo > 0)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('csv', type=Path)
    parser.add_argument('--measure', type=Path, nargs=3, metavar=('SET', 'INCUMBENT', 'CANDIDATE'))
    args = parser.parse_args()
    if args.measure:
        data = list(measure(*args.measure))
        with args.csv.open('x') as f:
            writer = csv.writer(f, lineterminator='\n')
            writer.writerow(FIELDS)
            writer.writerows(data)
    with args.csv.open() as f:
        reader = csv.reader(f)
        if tuple(next(reader)) != FIELDS:
            sys.exit("bad CSV heading")
        result = compare((rid, int(at), int(y), int(a), int(b)) for rid, at, y, a, b in reader)
    print(json.dumps(result, indent=2))
