"""Compare the observable heap boundary across all four execution modes."""
import os
import random
import subprocess
import sys
import tempfile
import textwrap
from pathlib import Path

SEED = 3139
MIB = 1 << 20


def cases():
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
    ballast = max(0, cap - 2 * MIB)
    if expr == "args of null":
        ballast = cap - pad - 500000 - (pad % 100000)
    source = f'''ballast is buffer of {ballast // 8}
pad is buffer of {pad // 8}
xs is []
ys is []
i is 0
j is 0
try:
    loop while i < 5000:
        if (i % {cadence}) == 0:
            t is {expr}
        xs is append of [xs, "{'x' * 1024}" + (str of i)]
        i is i + 1
catch e:
    print of e.kind
    print of i
'''
    probe = f'''loop while j < 50000:
    ys is append of [ys, "{'y' * 53}" + (str of j)]
    j is j + 1
    if (j % 10) == 0:
        print of j
'''
    if where == "nested":
        return source + "    try:\n" + textwrap.indent(probe, "        ") + "    catch inner:\n        print of inner.kind\n        print of j\n"
    return source + textwrap.indent(probe, "    " if where == "handler" else "")


def check(binary, script, tape, path, case):
    name, size, cap, pad, cadence, where = case
    arg = f'"{path}"'
    if name == "args":
        arg = "null"
    elif name == "random_normal":
        arg = f"[{size}, 1]"
    script.write_text(program(f"{name} of {arg}", cap, pad, cadence, where))
    cmd = [binary, str(script)] + (["abc"] * size if name == "args" else [])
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
    data = tape.read_bytes()
    if prefix not in data:
        raise AssertionError(("missing producer", case))
    return prefix + b"!" in data


def main(binary):
    raised = set()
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
                if check(binary, root / "test.eigs", root / "run.tape", path, case):
                    raised.add((name, where))
            except Exception as exc:
                raise RuntimeError(f"seed={SEED} case={index} {case}") from exc
    for name in ("ls", "args"):
        for where in ("handler", "after", "nested"):
            if (name, where) not in raised:
                raise AssertionError(("missing recorded limit", name, where))
    print(f"PASS: {index + 1} heap replay programs (seed {SEED})")


if __name__ == "__main__":
    main(sys.argv[1])
