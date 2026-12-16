"""Seeded weak-read property. Run from a suite directory with the binary as argv[1]."""
import os
from pathlib import Path
import random
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory
from textwrap import indent

SEED = 3110
OWNERS = ("name", "list", "dict", "closure", "caller", "module")
USES = ("truth", "field", "index", "store", "call", "compare")
PRELUDE = """import weakfixture
define hold(x) as:
    return () => x
define consume(x) as:
    return x.k
keeper is hold of 1
extra is []
"""


def shapes():
    rng = random.Random(SEED)
    # Each container kind visits every position, including both endpoints.
    positions = {kind: rng.sample(range(51), 51) for kind in ("list", "dict")}

    def noise():
        return [rng.randint(1, 1000) for _ in range(rng.randint(0, 20))]

    for large in (False, True):
        for owner in OWNERS:
            for use in USES:
                for _ in range(7):
                    index = depth = 0
                    if owner in positions:
                        index = positions[owner].pop() if positions[owner] else rng.randint(0, 50)
                        depth = rng.randint(1, 6)
                    yield large, owner, use, index, depth, noise(), noise()


def loop(use, value, n):
    step = "hits is hits + 1"
    body = {
        "truth": f"if {value}:\n    {step}",
        "field": f"hits is hits + {value}.k",
        "index": f"hits is hits + {value}[keyname]",
        "store": f"tmp is {value}\nhits is hits + tmp.k\ntmp is null",
        "call": f"hits is hits + (consume of {value})",
        "compare": f"if {value} != null:\n    {step}",
    }[use]
    return f"""hits is 0
j is 0
loop while j < {n}:
{indent(body, '    ')}
    j is j + 1
assert of (hits == {n})
"""


def program(i, shape, timing):
    _, owner, use, index, depth, before, after = shape
    target = '{"k": 1}'
    access = "strong"
    if owner in ("list", "dict"):
        for _ in range(depth):
            if owner == "list":
                target = "[" + "0, " * index + target + "]"
                access += f"[{index}]"
            else:
                fields = "".join(f'"x{k}": 0, ' for k in range(index))
                target = "{" + fields + '"item": ' + target + "}"
                access += ".item"
    elif owner == "closure":
        target = "hold of " + target
        access = "(strong of null)"
    elif owner == "module":
        access = "weakfixture.strong"

    def noise(prefix, sizes):
        return "".join(f"local {prefix}{k} is range of {n}\n" for k, n in enumerate(sizes))

    setup = noise("left", before)
    if owner != "module":
        setup += f"local strong is {target}\n"
    setup += f"local handle is weak_ref of {access}\n"
    setup += noise("right", after)
    weak = "(weak_get of handle)"
    read = f"""local keyname is "k"
local tmp is null
local hits is 0
local j is 0
eprint of "begin{i}"
{loop(use, weak, 1000)}eprint of "end{i}"
"""
    if timing:
        # Do not introduce another strong root until weak timing has ended.
        read += f"""local start is monotonic_ms of null
{loop(use, weak, 10000)}local elapsed is (monotonic_ms of null) - start
local direct is weak_get of handle
start is monotonic_ms of null
{loop(use, "direct", 10000)}local baseline is (monotonic_ms of null) - start
print of [elapsed, baseline]
"""
    prefix = ""
    if owner == "caller":
        prefix = f"define read{i}(handle) as:\n" + indent(read, "    ")
        read = f"read{i} of handle\n"
    return (prefix + f"define run{i}() as:\n" + indent(setup + read, "    ")
            + f"run{i} of null\n")


def main():
    cases = list(shapes())
    timing = "--time" in sys.argv
    ratios = []
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / "reads.eigs"
        path.with_name("weakfixture.eigs").write_text('strong is {"k": 1}\n')
        # Independent programs share only the fixed heap setup in each batch.
        for first in range(0, len(cases), 12):
            src = PRELUDE
            if cases[first][0]:
                src += """i is 0
loop while i < 100000:
    append of [extra, hold of i]
    i is i + 1
"""
            batch = range(first, first + 12)
            src += "".join(program(i, cases[i], timing) for i in batch)
            path.write_text(src)
            result = subprocess.run([sys.argv[1], str(path)], text=True,
                                    env=dict(os.environ, EIGS_GC_DEBUG="1"),
                                    capture_output=True, timeout=120)
            # Recovering sanitizers can exit successfully. Inspect both
            # streams before extracting timings or discarding setup lines.
            classifier = Path(__file__).with_name("lsan_classify.sh")
            verdict = subprocess.run(
                ["sh", "-c", '. "$1" || exit 1; lsan_classify "$(cat)"; test "$?" -eq 2',
                 "weak-shapes", str(classifier)],
                input=result.stdout + "\n" + result.stderr, text=True)
            if verdict.returncode:
                raise SystemExit(f"seed={SEED} batch starting at {first}:\n"
                                 + result.stdout + result.stderr)
            lines = iter(result.stderr.splitlines())
            times = iter(result.stdout.splitlines())
            for i in batch:
                try:
                    next(line for line in lines if line == f"begin{i}")
                    count = 0
                    while (line := next(lines)) != f"end{i}":
                        count += line.startswith("[gc] universe ")
                    if count > 2:
                        raise ValueError(f"{count} collections in 1000 reads")
                    if timing:
                        weak, plain = map(float, next(times).strip("[]").split(","))
                        ratios.append((weak / plain, i))
                except (ValueError, StopIteration, ZeroDivisionError) as exc:
                    raise SystemExit(f"seed={SEED} case={i} {cases[i]}: {exc}\n"
                                     + result.stderr[-1500:]) from exc
            result.check_returncode()
    print(f"seed={SEED} passed {len(cases)} weak-read programs")
    if timing:
        print("median weak/plain", median(r for r, _ in ratios))
        for ratio, i in sorted(ratios, reverse=True)[:5]:
            print(f"{ratio:.3f}x case={i} {cases[i]}")


if __name__ == "__main__":
    main()
