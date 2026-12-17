"""Compare the observable heap boundary across all four execution modes."""
import json
import os
from collections import Counter
import random
import subprocess
import sys
import tempfile
import textwrap
from pathlib import Path

SEED = 3139
MIB = 1 << 20


def cases():
    # Leave unreachable cycles on both sides of the failed listing.
    for pad in (196608, 131072, 163840, 0, 262144, 327680):
        yield "ls", 1500, 4 * MIB, pad, 16, "cycles"
    # Force a refusal building argv, then cross the recovery allowance
    # copying the long tail. Sweep the headroom
    # because the runtime's initial live set depends on the build.
    for i in range(32):
        yield "args", 4096, (4 + i % 4) * MIB, 204800 + i * 1024, 16, "pending"
    rng = random.Random(SEED)
    for i in range(54):
        for name in ("ls", "args", "read_bytes", "read_text", "random_normal", "read_bytes_buf"):
            size = rng.choice((300, 600, 900, 1500, 3000)) if name in ("ls", "args") else rng.randint(512, 4096)
            cap = rng.randint(2, 32) * MIB
            pad = rng.randrange(0, MIB + 1, 4096)
            if i == 53:
                pad = 0
            cadence = rng.choice((4, 8, 16, 32) if name in ("ls", "args") else (32, 48, 64, 96))
            if name == "args":
                size += 2500
            yield name, size, cap, pad, cadence, ("handler", "after", "nested")[i % 3]


def program(expr, cap, pad, cadence, where):
    # Keep large caps affordable while varying the distance to the first refusal.
    ballast = cap - 2 * MIB
    if where == "pending":
        ballast = cap - pad
        pad = 0
    elif expr == "args of null":
        ballast = cap - pad - 500000 - (pad % 100000)
    elif where != "cycles":
        ballast = max(0, ballast - (pad % (MIB // 2)))
    cycle = ""
    if where == "cycles":
        cycle = f'cy is ["{"c" * 512}" + (str of i)]\nappend of [cy, cy]\n'
    source = f'''ballast is buffer of {ballast // 8}
pad is buffer of {pad // 8}
xs is []
ys is []
i is 0
j is 0
try:
    loop while i < 5000:
{textwrap.indent(cycle, "        ")}        if (i % {cadence}) == 0:
            t is {expr}
        xs is append of [xs, "{'x' * 1024}" + (str of i)]
        i is i + 1
catch e:
    print of e.kind
    print of i
'''
    probe = f'''loop while j < 50000:
{textwrap.indent(cycle, "    ")}    ys is append of [ys, "{'y' * 53}" + (str of j)]
    j is j + 1
    if (j % 10) == 0:
        print of j
'''
    if where == "nested":
        return source + "    try:\n" + textwrap.indent(probe, "        ") + "    catch inner:\n        print of inner.kind\n        print of j\n"
    return source + textwrap.indent(probe, "    " if where != "after" else "")


def check(binary, script, tape, path, case):
    name, size, cap, pad, cadence, where = case
    arg = f'"{path}"'
    if name == "args":
        arg = "null"
    elif name == "random_normal":
        arg = f"[{size}, 1]"
    script.write_text(program(f"{name} of {arg}", cap, pad, cadence, where))
    cmd = [binary, str(script)]
    if name == "args":
        cmd.extend(["a" if where == "pending" else "abc"] * size)
        if where == "pending":
            cmd[-3:] = ["b" * 58000] * 3
    env = dict(os.environ, EIGS_MAX_HEAP=str(cap), EIGS_JIT_OFF="1")
    for key in ("EIGS_TRACE", "EIGS_REPLAY", "EIGS_REPLAY_STRICT"):
        env.pop(key, None)
    modes = {
        "plain": {},
        "record": {"EIGS_TRACE": str(tape)},
        "strict": {"EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "1"},
        "lenient": {"EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "0"},
    }
    for mode, extra in modes.items():
        run = subprocess.run(cmd, env={**env, **extra}, capture_output=True, timeout=30)
        result = run.returncode, run.stdout
        if mode == "plain":
            expected = result
        if (result != expected or run.returncode != int(where != "nested")
                or not run.stdout.startswith(b"limit\n")
                or b"Sanitizer" in run.stderr or b"runtime error:" in run.stderr):
            raise AssertionError((case, mode, expected[0], expected[1][-80:], run.returncode,
                                  run.stdout[-80:], run.stderr[-500:]))
    prefix = f"N 0 {name}=".encode()
    values = [line[len(prefix):] for line in tape.read_bytes().splitlines()
              if line.startswith(prefix)]
    if not values:
        raise AssertionError(("missing producer", case))
    for value in values:
        if value.startswith(b"!"):
            fields = json.loads(value[1:])
            if len(fields) != 9 or fields[:2] != ["limit", "heap cap exceeded"]:
                raise AssertionError(("unexpected raise", case, fields))
            return fields[5]
    return None


def check_rerecord(binary, root):
    script, tape, copy = root / "test.eigs", root / "run.tape", root / "copy.tape"
    script.write_text(f'print of ls of "{root / "1500"}"\n')
    env = os.environ.copy()
    for key in ("EIGS_MAX_HEAP", "EIGS_REPLAY", "EIGS_REPLAY_STRICT", "EIGS_TRACE"):
        env.pop(key, None)
    cmd = [binary, str(script)]
    record = subprocess.check_output(cmd, timeout=30, env={
        **env, "EIGS_MAX_HEAP": str(4 * MIB), "EIGS_TRACE": str(tape)})
    replay = subprocess.check_output(cmd, timeout=30, env={
        **env, "EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "1", "EIGS_TRACE": str(copy)})
    if record != replay or not copy.read_bytes().startswith(b"V 17 "):
        raise AssertionError("re-recording a capped listing must preserve v17")


def main(binary):
    raised = Counter()
    shapes = Counter()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for index, case in enumerate(cases()):
            name, size, *_, where = case
            path = root / "input"
            if name == "ls":
                path = root / str(size)
                if not path.exists():
                    path.mkdir()
                    for entry in range(size):
                        (path / str(entry)).touch()
            elif name.startswith("read_"):
                path.write_bytes(b"a" * size)
            try:
                pending = check(binary, root / "test.eigs", root / "run.tape", path, case)
                if pending is not None:
                    raised[name] += 1
                    shapes[name, where] += 1
                    if where == "pending":
                        shapes["pending=1"] += pending
            except Exception as exc:
                raise RuntimeError(f"seed={SEED} case={index} {case}") from exc
        check_rerecord(binary, root)
    for name in ("ls", "args", "read_bytes", "read_text", "random_normal", "read_bytes_buf"):
        print(f"{name}: {raised[name]} recorded raises")
    # The other four producers deliver a pending crossing at dispatch.
    for name in ("ls", "args"):
        if raised[name] < 10:
            raise AssertionError(("too few recorded raises", name, raised[name]))
        for where in ("handler", "after", "nested"):
            if not shapes[name, where]:
                raise AssertionError(("missing recorded limit", name, where))
    print(f"pending=1: {shapes['pending=1']}, cycles: {shapes['ls', 'cycles']}")
    if shapes["pending=1"] < 20 or not shapes["ls", "cycles"]:
        raise AssertionError(("missing raise shape", shapes))
    print(f"PASS: {index + 1} heap replay programs (seed {SEED})")


if __name__ == "__main__":
    main(sys.argv[1])
