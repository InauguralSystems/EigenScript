"""Seeded weak-read property. Run from a suite directory with the binary as argv[1].

Every generated program reads one weak handle 1,000 times between debug
markers and must run at most 2 collections there. With --time it also times
5 repeats of 10,000 weak reads and 5 repeats of the same loop on a direct
reference, and fails when any single program's median weak loop exceeds
WEAK_TIME_LIMIT times its median plain loop (#3116). --limit=X overrides
the limit for a measurement run.
"""
import os
from pathlib import Path
import random
import re
from statistics import median
import subprocess
import sys
from tempfile import TemporaryDirectory
from textwrap import indent

SEED = 3116
WEAK_TIME_LIMIT = 10.0
REPEATS = 5
# Where the target lives. "task" keeps it only in a suspended cooperative
# task's frame, "global" in a module-scope binding written from a function.
OWNERS = ("name", "global", "list", "dict", "closure", "caller", "module", "task")
# How each read is consumed. "ncall" passes it to a function defined in the
# reader's own scope; "holder" to a closure whose captured frame holds
# sibling locals of its own.
USES = ("truth", "field", "index", "store", "call", "ncall", "holder", "compare")
# "withfn" targets carry a function that closes over the scope that made them.
TARGETS = ("plain", "withfn", "self")
# Weak targets with no GC edges of their own: a chain must end on them.
LEAVES = {"textbuilder": "text_builder_new of null", "buffer": "buffer of 8"}
SIBLING_SIZES = (0, 1, 10, 1000, 10000, 100000)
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
                for _ in range(4):
                    index = depth = 0
                    if owner in positions:
                        index = positions[owner].pop() if positions[owner] else rng.randint(0, 50)
                        depth = rng.randint(1, 6)
                    yield dict(large=large, owner=owner, use=use, index=index, depth=depth,
                               before=noise(), after=noise(),
                               siblings=rng.choice(SIBLING_SIZES),
                               nested=rng.random() < 0.25,
                               target=rng.choice(TARGETS))
    # Leaf targets (no owned edges of their own) under every owner that
    # wraps a fresh target, read with the largest sibling scope.
    for leaf in LEAVES:
        for owner in ("name", "global", "list", "dict", "closure", "caller"):
            depth = rng.randint(1, 6) if owner in ("list", "dict") else 0
            yield dict(large=False, owner=owner, use="truth",
                       index=rng.randint(0, 50) if depth else 0, depth=depth,
                       before=noise(), after=noise(), siblings=100000,
                       nested=True, target=leaf)


def loop(use, value, n, i):
    step = "hits is hits + 1"
    body = {
        "truth": f"if {value}:\n    {step}",
        "field": f"hits is hits + {value}.k",
        "index": f"hits is hits + {value}[keyname]",
        "store": f"tmp is {value}\nhits is hits + tmp.k\ntmp is null",
        "call": f"hits is hits + (consume of {value})",
        "ncall": f"hits is hits + (nconsume{i} of {value})",
        "holder": f"hits is hits + (holdcall of {value})",
        "compare": f"if {value} != null:\n    {step}",
    }[use]
    return f"""hits is 0
j is 0
loop while j < {n}:
{indent(body, '    ')}
    j is j + 1
assert of (hits == {n})
"""


def siblings(prefix, n, nested):
    """Sibling locals of n elements: numbers, or one small list each."""
    if not nested:
        return f"local {prefix} is range of {n}\n"
    return (f"local {prefix} is []\nlocal {prefix}i is 0\n"
            f"loop while {prefix}i < {n}:\n    append of [{prefix}, [{prefix}i]]\n"
            f"    {prefix}i is {prefix}i + 1\n")


def timed(use, value, i, name):
    reps = "".join(f"""start is monotonic_ns of null
{loop(use, value, 10000, i)}append of [{name}, (monotonic_ns of null) - start]
""" for _ in range(REPEATS))
    return f"local {name} is []\nlocal start is 0\n" + reps


def program(i, s, timing):
    owner, use, target_kind = s["owner"], s["use"], s["target"]
    target = "tg"
    if owner in ("list", "dict"):
        for _ in range(s["depth"]):
            if owner == "list":
                target = "[" + "0, " * s["index"] + target + "]"
            else:
                fields = "".join(f'"x{k}": 0, ' for k in range(s["index"]))
                target = "{" + fields + '"item": ' + target + "}"
    elif owner == "closure":
        target = "hold of " + target

    def noise(prefix, sizes):
        return "".join(f"local {prefix}{k} is range of {n}\n" for k, n in enumerate(sizes))

    setup = noise("left", s["before"])
    setup += siblings("sib", s["siblings"], s["nested"])
    if owner == "task":
        setup += f"""shared{i} is []
define worker{i}(x) as:
    local t is {{"k": 1}}
    {"t.f is () => t.k" if target_kind == "withfn" else "t.self is t" if target_kind == "self" else "t.z is 0"}
    append of [shared{i}, weak_ref of t]
    local m is task_recv of null
    return t.k
local tid is task_spawn of [worker{i}, 1]
task_yield of null
local handle is shared{i}[0]
shared{i} is null
"""
    else:
        if owner != "module":
            # The target is built first, so a cycle or a function field works
            # for every owner, then wrapped and its temporary name dropped.
            setup += f"local tg is {LEAVES.get(target_kind, '{\"k\": 1}')}\n"
            if target_kind == "textbuilder":
                # An empty builder reads false; the truth loop counts hits.
                setup += 'text_builder_append of [tg, "x"]\n'
            if target_kind == "withfn":
                setup += "tg.f is () => (len of sib)\n"
            elif target_kind == "self":
                setup += "tg.self is tg\n"
            # The handle comes from tg, so no read calls the holder: a call
            # would leave its parked env linked to the captured target.
            name = f"gstrong{i}" if owner == "global" else "local strong"
            setup += f"local handle is weak_ref of tg\n{name} is {target}\ntg is null\n"
        else:
            setup += "local handle is weak_ref of weakfixture.strong\n"
    setup += noise("right", s["after"])
    # A closure holder: its captured frame keeps a sibling of the same size.
    holder = ""
    if use == "holder":
        holder = (f"define mkholder{i}() as:\n"
                  + indent(siblings("hsib", s["siblings"], s["nested"])
                           + "local hobj is {\"k\": 0}\nreturn (x) => x.k + hobj.k\n", "    ")
                  + f"local holdcall is mkholder{i} of null\n")
    nested_fn = f"define nconsume{i}(x) as:\n    return x.k + (len of sib) * 0\n" if use == "ncall" else ""
    weak = "(weak_get of handle)"
    read = f"""local keyname is "k"
local tmp is null
local hits is 0
local j is 0
{nested_fn}{holder}eprint of "begin{i}"
{loop(use, weak, 1000, i)}eprint of "end{i}"
"""
    if timing:
        # Every weak repeat runs before the direct reference exists.
        read += (timed(use, weak, i, "wt")
                 + "local direct is weak_get of handle\n"
                 + timed(use, "direct", i, "pt")
                 + "print of [wt, pt]\ndirect is null\n")
    prefix = ""
    if owner == "caller":
        sib = siblings("sib", s["siblings"], s["nested"])
        prefix = f"define read{i}(handle) as:\n" + indent(sib + read, "    ")
        read = f"read{i} of handle\n"
    release = ""
    if owner == "task":
        release = "task_send of [tid, 1]\nassert of ((task_join of tid) == 1)\n"
    elif owner == "global":
        release = f"gstrong{i} is null\n"
    elif owner != "module":
        release = "strong is null\n"
    release += 'eprint of f"after {(weak_get of handle) == null}"\n'
    pre = f"gstrong{i} is null\n" if owner == "global" else ""
    return (pre + prefix + f"define run{i}() as:\n" + indent(setup + read + release, "    ")
            + f"run{i} of null\n")


def check_sanitizer(result):
    # Recovering sanitizers can exit successfully. Inspect both streams.
    classifier = Path(__file__).with_name("lsan_classify.sh")
    return subprocess.run(
        ["sh", "-c", '. "$1" || exit 1; lsan_classify "$(cat)"; test "$?" -eq 2',
         "weak-shapes", str(classifier)],
        input=result.stdout + "\n" + result.stderr, text=True).returncode


def main():
    cases = list(shapes())
    timing = "--time" in sys.argv
    limit = WEAK_TIME_LIMIT
    part, parts = 0, 1
    for arg in sys.argv:
        if arg.startswith("--limit="):
            limit = float(arg.split("=", 1)[1])
        elif arg.startswith("--part="):
            # --part=K/N runs every Nth batch from batch K, so a long
            # measurement can be split into separate runs.
            part, parts = map(int, arg.split("=", 1)[1].split("/"))
            if not 0 <= part < parts:
                raise SystemExit(f"bad {arg}")
    ratios = []
    over = []
    with TemporaryDirectory() as tmp:
        path = Path(tmp) / "reads.eigs"
        path.with_name("weakfixture.eigs").write_text('strong is {"k": 1}\n')
        # Independent programs share only the fixed heap setup in each batch.
        batch_size = 8
        firsts = list(range(0, len(cases), batch_size))[part::parts]
        cases_run = sum(min(batch_size, len(cases) - f) for f in firsts)
        for first in firsts:
            src = PRELUDE
            if cases[first]["large"]:
                src += """i is 0
loop while i < 100000:
    append of [extra, hold of i]
    i is i + 1
"""
            batch = range(first, min(first + batch_size, len(cases)))
            src += "".join(program(i, cases[i], timing) for i in batch)
            path.write_text(src)
            try:
                result = subprocess.run([sys.argv[1], str(path)], text=True,
                                        env=dict(os.environ, EIGS_GC_DEBUG="1"),
                                        capture_output=True, timeout=600)
            except subprocess.TimeoutExpired:
                raise SystemExit(f"seed={SEED} batch starting at {first} "
                                 f"(cases {first}..{batch[-1]}) ran past 600 s: "
                                 "a read is far slower than its bound") from None
            if check_sanitizer(result):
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
                    after = next(line for line in lines if line.startswith("after "))
                    # A module keeps its binding; every other owner was dropped.
                    if after != f"after {'false' if cases[i]['owner'] == 'module' else 'true'}":
                        raise ValueError(f"handle still live after its owner went: {after}")
                    if timing:
                        nums = [float(x) for x in re.findall(r"-?\d+(?:\.\d+)?", next(times))]
                        if len(nums) != 2 * REPEATS:
                            raise ValueError(f"expected {2 * REPEATS} timings, got {nums}")
                        weak, plain = median(nums[:REPEATS]), median(nums[REPEATS:])
                        ratio = weak / plain
                        ratios.append((ratio, i))
                        if ratio > limit:
                            over.append((ratio, i))
                except (ValueError, StopIteration, ZeroDivisionError) as exc:
                    raise SystemExit(f"seed={SEED} case={i} {cases[i]}: {exc}\n"
                                     + result.stderr[-1500:]) from exc
            if result.returncode:
                raise SystemExit(f"seed={SEED} batch starting at {first} exited "
                                 f"{result.returncode}:\n{result.stderr[-1500:]}")
    print(f"seed={SEED} passed {cases_run} of {len(cases)} weak-read programs"
          f" (part {part}/{parts}, <= 2 collections per 1000 reads)")
    if timing:
        if len(ratios) != cases_run:
            raise SystemExit(f"timed {len(ratios)} of {cases_run} programs")
        print("median weak/plain", round(median(r for r, _ in ratios), 3))
        for ratio, i in sorted(ratios, reverse=True)[:10]:
            print(f"{ratio:.3f}x case={i} {cases[i]}")
        if over:
            for ratio, i in sorted(over, reverse=True):
                print(f"OVER {limit}x: {ratio:.3f}x case={i} {cases[i]}")
            raise SystemExit(f"{len(over)} of {cases_run} programs read more than "
                             f"{limit}x slower than a plain read")


if __name__ == "__main__":
    main()
