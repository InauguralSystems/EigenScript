#!/usr/bin/env python3
"""Repeat the public draw from https://api.drand.sh/public/6648927 offline (#2404)."""
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import seal


def verify(out):
    if seal.families.sha() != '3acedd906d78b9a15389d25d9404b3d778a46d8ca665d72b503ce16f32f2268e':
        sys.exit('the frozen Round 3 generator changed')
    beacon = json.loads((HERE / 'drand-6648927.json').read_text())
    seal.draw(beacon, 6648927, out, portable=True)
    corpus = json.loads((out / 'corpus.json').read_text())
    rows = {r['id']: r for r in corpus['rows']}
    if len(rows) != len(corpus['rows']) or len(rows) != 246:
        sys.exit('expected all 246 distinct rows of the fixed draw')
    if 'portable_seal.py sha256' not in corpus['note']:
        sys.exit('missing portable generator identity')
    if rows['f16_2_0']['props']['limit'] != -14.689339464031033:
        sys.exit('f16_2_0: wrong limit at the FMA-sensitive draw')
    if rows['f02_0']['props']['limit'] != 1.2056623814161864:
        sys.exit('f02_0: changed zeta sum')


if __name__ == '__main__':
    verify(Path(sys.argv[1]))
