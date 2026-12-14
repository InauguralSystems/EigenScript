#!/usr/bin/env python3
"""Require a direct axiom report for every explicit EigenCore theorem."""
from collections import Counter
from pathlib import Path
import re
import subprocess
import sys

LEAN = Path(__file__).resolve().parents[1] / 'spec/lean'
DEFINITIONS = ['EigenCore.evalExpr', 'EigenCore.run', 'EigenCore.tapeSerialize', 'EigenCore.tapeParse']
ALLOWED = {'propext', 'Classical.choice', 'Quot.sound'}


def lean(file, source=None):
    p = subprocess.run(['lake', 'env', 'lean', file], cwd=LEAN, text=True,
                       input=source, capture_output=True)
    if p.returncode:
        sys.exit(p.stdout + p.stderr)
    return p.stdout


def check_reports(expected, output):
    # A prime can be part of the name immediately before Lean's closing quote.
    reports = re.findall(
        r"^'(.+)' (?:depends on axioms:\s*\[([^]]*)\]|does not depend on any axioms)$",
        output, re.M)
    want = Counter(expected)
    got = Counter(name for name, _ in reports)
    if got != want:
        raise ValueError(f'axiom gate: missing {dict(want-got)}, extra {dict(got-want)}')
    unexpected = {a.strip() for _, axioms in reports for a in axioms.split(',')
                  if a.strip()} - ALLOWED
    if unexpected:
        raise ValueError('axiom gate: unexpected axioms: ' + ', '.join(sorted(unexpected)))


def main():
    claims = sorted(re.findall(r'^claim (.+)$', lean('Tests/Inventory.lean'), re.M))
    if not claims:
        sys.exit('axiom gate: derived theorem population is empty')
    expected = claims + DEFINITIONS
    source = 'import EigenCore\n' + ''.join(f'#print axioms {name}\n' for name in expected)
    output = lean('--stdin', source)
    try:
        check_reports(expected, output)
    except ValueError as e:
        sys.exit(str(e))
    print(f'axiom gate: {len(claims)} derived theorem(s), {len(DEFINITIONS)} evaluator/serializer definition(s), allowed axioms only')


if __name__ == '__main__':
    main()
