"""Run #2724's calibration rows, #2428 and the design-round-2 probes."""
from itertools import accumulate
import json
import math
from pathlib import Path
import random
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
ORACLE = ROOT / "tools" / "observer_oracle"
sys.path.insert(0, str(ORACLE))
import score


def straight(binary, name, xs, checkpoints):
    row = dict(id=name, n=len(xs)-1, gen={"kind": "closed"}, checkpoints=checkpoints)
    with tempfile.TemporaryDirectory() as tmp:
        program = Path(tmp) / "probe.eigs"
        program.write_text(score.emit_straight(row, xs, None))
        rc, lines, errors, _, _ = score.run(binary, str(program), {"EIGS_JIT_OFF": "1"})
    got = score.parse_run(row, checkpoints, 'straight', rc, lines, errors, xs, None)
    return sum(r['converged'] for r in got.values())


def main(binary):
    wanted = {'harmonic': [300, 2000], 'log_n': [300], 'ml_loss_power': [2000]}
    corpus = json.loads((ORACLE / "corpus.json").read_text())
    by_id = {r['id']: r for r in corpus['rows']}
    run = score.measure(binary, {'rows': [by_id[r] for r in wanted]}, score.capabilities(binary)[1])
    score.check_witnessed(run)
    for rid, times in wanted.items():
        for at in times:
            print(rid, at, {'/'.join(key): run['read'][key + (rid, at, 'converged')] for key in score.ARMS})
    sqrt = score.generate(by_id['sqrt_n']['gen'], 2000)
    print("sqrt_n@2000", straight(binary, 'sqrt_n', sqrt, [2000]))
    # Run LE1b through its prints, excluding the assertions about the incumbent.
    source = (ROOT / 'tests' / 'test_loop_exit.eigs').read_text()
    case = source[source.index('x is 1000000.0\n'):source.index('assert of [__loop_iterations__ == 9')]
    p = subprocess.run([binary, '-e', case], env=score.scrubbed({}), capture_output=True, text=True,
                       timeout=15, check=True)
    print("LE1b", *p.stdout.split())
    rng = random.Random(2724)
    noisy = [x + rng.uniform(-1e-3, 1e-3) for x in accumulate(1 / n for n in range(1, 3001))]
    print('F2 noisy harmonic, positive prefixes of 3000',
          straight(binary, 'noisy', noisy, list(range(3000))))
    # The F4 witness separates the max-ratio rule from its geometric-only
    # mutation. Both use the same last nine ratios and the current tolerance.
    f4 = [5e-4 * 0.8**i for i in range(9)]
    f4.append(f4[-1] * 0.99)
    geo = (f4[-1] / f4[0])**(1/9)
    newest = f4[-1] / f4[-2]
    print('F4 travel (max, geometric only), tolerance',
          *(f4[-1] * r / (1-r) for r in [max(geo, newest), geo]), 1e-3 * (1+sum(f4)))
    examples = {
        'F1_warmup': [1.0, 1.2, 1.4, 1.6] + [0.2 + 1.4/math.sqrt(i-2) for i in range(4, 13)],
        'F1_reversal': list(accumulate([5e-4] + [-4e-4 * 0.99**i for i in range(9)], initial=1.0)),
        'F3_tiny': list(accumulate([5e-4 * 0.99**i for i in range(29)] + [1e-6], initial=1.0)),
        'F4_ratio': list(accumulate(f4, initial=1.0)),
        'F8_power': [1 + 1/math.sqrt(n) for n in range(249990, 250001)],
    }
    for name, xs in examples.items():
        print(name, straight(binary, name, xs, [len(xs)-1]))


if __name__ == "__main__":
    main(str(Path(sys.argv[1]).resolve()))
