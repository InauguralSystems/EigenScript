"""#2298. Classify the actual binary inputs exactly, then solve at 80 digits."""
from decimal import Decimal, getcontext
from fractions import Fraction
from pathlib import Path
import json
import math
import random
import subprocess
import sys
import tempfile

getcontext().prec = 80
ROOT = Path(__file__).resolve().parents[1]
REPRO = (0., 0., 1771450.845521109, 1771450.8459096379, 0., 0.01874238839135805)


def population():
    rng = random.Random(2298)
    yield REPRO
    for scale in (1e-6, 1., 1e6):
        for exponent in range(11):
            r = scale * 10**(-exponent)
            for _ in range(6):
                angle = rng.uniform(0, math.tau)
                d = scale + rng.uniform(-.99, .99) * r
                yield 0., 0., scale, d*math.cos(angle), d*math.sin(angle), r
        for shift in (0, 4, 16, 32, 48):
            r = scale * (1 - 2.**(-shift-2))
            for ratio in (1e-14, 1e-10, 1e-6, .01, .9, 1.5, 2.):
                yield 0., 0., scale, scale*ratio, 0., r
                yield 0., 0., scale, scale*ratio, 0., scale
    # Binary-exact 3-4-5 and axial tangencies. Neighbours include
    # separation, containment and crossings on both sides of h/r=1e-6.
    for unit in (2.**-20, 1., 2.**17):
        for r, s in ((3, 2), (7, 2)):
            for x, y in ((3, 4), (5, 0)):
                for delta in (0., -1e-11, -1e-14, 1e-14, 1e-11):
                    yield 0., 0., r*unit, (x+delta)*unit, y*unit, s*unit


def variants():
    for _, _, r, x, y, s in population():
        for sign in (1, -1):
            for a, b in ((0., 0.), (-sign*x, -y)):
                first, second = (a, b, r), (a+sign*x, b+y, s)
                yield first+second
                yield second+first


def reference(case):
    x, y, r, u, v, s = map(Fraction, case)
    q = (u-x)**2 + (v-y)**2
    if not q or q > (r+s)**2 or q < (r-s)**2:
        return [], 0.
    # Rational foot of the perpendicular from the first centre.
    t = (q+r*r-s*s)/(2*q)
    height2 = r*r - q*t*t
    def dec(f):
        return Decimal(f.numerator)/Decimal(f.denominator)
    k = dec(height2/q).sqrt()
    points = [(float(dec(x+t*(u-x)) + sign*k*dec(v-y)),
               float(dec(y+t*(v-y)) - sign*k*dec(u-x)))
              for sign in ((1, -1) if height2 else (1,))]
    return points, math.sqrt(height2)


def good(case, points, expected, height):
    bound = 128 * sys.float_info.epsilon * max(map(abs, case))
    if len(points) != len(expected):
        if not (len(points) == 1 and 0 < height < 1e-6*min(case[2], case[5])):
            return False
        expected = [tuple((a+b)/2 for a, b in zip(*expected))]
    return all(math.dist(p, e) <= bound and
               all(abs(math.dist(p, case[i:i+2])-case[i+2]) <= bound for i in (0, 3))
               for p, e in zip(points, expected))


def main():
    frozen = (ROOT/'tests/test_geometry_scale_2296.eigs').read_text()
    old = frozen[frozen.index('define _main_circle_intersection_points'):frozen.index('define abs_2296')]
    cases = list(variants())
    totals = [0]*4
    failures = []
    with tempfile.TemporaryDirectory() as d:
        script = Path(d)/'circle.eigs'
        data = Path(d)/'cases.json'
        data.write_text(json.dumps(cases))
        args = ', '.join(f'c[{i}]' for i in range(6))
        script.write_text(f'''import geometry
{old}
for c in json_decode of (read_text of "{data}"):
    print of [_main_circle_intersection_points of [{args}], geometry.circle_intersection_points of [{args}]]
''')
        proc = subprocess.run([sys.argv[1], str(script)], text=True, stdout=subprocess.PIPE, check=True)
        lines = proc.stdout.splitlines()
        if len(lines) != len(cases):
            raise ValueError((len(lines), len(cases)))
        for case, line in zip(cases, lines):
            expected, height = reference(case)
            old, new = json.loads(line)
            before, after = (good(case, p, expected, height) for p in (old, new))
            totals[int(not before) + 2*int(not after)] += 1
            if not after and len(failures) < 4:
                failures.append((case, expected, new))
    print("both right, fixed, regressed, both wrong", totals)
    if failures or not totals[1]:
        raise ValueError(failures)
    print("PASS: exact counts, coordinates and both circle residuals")


if __name__ == "__main__":
    main()
