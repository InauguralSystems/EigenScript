"""Compare the checked recurrence path with ordinary execution and an integer oracle."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


MATCH = """define sample as:
    match n:
        case 0:
            return -3
        case 1:
            return -3
        case 2:
            return 4
        case _:
            local drift is -2 + 1 * n
            local a is (-1) * (sample of (n - 1))
            local b is 1 * (sample of (n - 2))
            local c is (-2) * (sample of (n - 3))
            return drift + a + b + c
"""
CHAIN = """define sample(n) as:
    local value is 0
    if n == 0:
        value is -3
    elif n == 1:
        value is -3
    elif n == 2:
        value is 4
    else:
        value is -2 + 1 * n + (-1) * (sample of (n - 1)) + 1 * (sample of (n - 2)) + (-2) * (sample of (n - 3))
    return value
"""
FIB = """define fib as:
    if n <= 1:
        return n
    return (fib of (n - 1)) + (fib of (n - 2))
"""


def check_cases(path, mode):
    # The runner removes inherited EIGS_* settings. Select the JIT here
    # so the fallback cases get the same coverage as the fast path.
    def run(source, expected, enabled, flags=(), **settings):
        path.write_text(source)
        env = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
        env.update(EIGS_STRICT="1", EIGS_RECURRENCE_STATS="1", **mode, **settings)
        if enabled:
            env["EIGS_RECURRENCE"] = "1"
        p = subprocess.run([sys.argv[1], *flags, path], env=env, capture_output=True,
                           text=True, timeout=30)
        if p.returncode or p.stdout != expected:
            raise AssertionError((source, enabled, mode, settings, p.returncode, p.stdout, p.stderr))
        if not enabled:
            if p.stderr:
                raise AssertionError(p.stderr)
            return None
        stats = re.fullmatch(r"eigs-recurrence: plans=(\d+) calls=(\d+) steps=(\d+)\n", p.stderr)
        if not stats:
            raise AssertionError(f"Missing recurrence counters or unexpected stderr: {p.stderr!r}")
        return tuple(map(int, stats.groups()))


    def compare(source, expected, counts, **settings):
        run(source, expected, False, **settings)
        got = run(source, expected, True, **settings)
        if any(want is not None and want != actual for want, actual in zip(counts, got)):
            raise AssertionError((source, mode, settings, counts, got))

    values = [-3, -3, 4]
    for i in range(3, 21):
        values.append(i - 2 - values[-1] + values[-2] - 2 * values[-3])
    # Put the call inside a function to exercise a compiled caller when available.
    caller = """define invoke(n) as:
    return 0 + (sample of n)
print of (invoke of 20)
"""
    for definition in (MATCH, CHAIN):
        for driver in ("print of (sample of 20)\n", caller):
            compare(definition + driver, f"{values[20]}\n", (1, 1, 18))

    call = "print of (fib of 12)\n"
    no_plan = (0, 0, 0)
    no_calls = (None, 0, 0)  # Registration may precede a runtime guard.
    compare(FIB + call, "144\n", (1, 1, 11))
    fourth = FIB.replace("<= 1", "<= 3").rstrip() + " + (fib of (n - 3)) + (fib of (n - 4))\n"
    compare(fourth + call, "1174\n", (1, 1, 9))
    compare(FIB + call + """saved is fib
fib is (x) => x + 100
print of (saved of 14)
define via_alias(n) as:
    return 0 + (saved of n)
print of (via_alias of 14)
""", "144\n225\n225\n", (1, 1, 11))

    # A task handle can carry the integer payload zero. Preserve its type.
    compare(FIB + """print of (fib of 6.0)
print of (fib of (-9))
print of (task_alive of (fib of (task_self of null)))
try:
    print of (fib of true)
catch e:
    print of e.kind
""", "8.0\n-9\nfalse\ntype_mismatch\n", no_calls)

    # A correct prefix says nothing about later branches or observable writes.
    delayed = FIB.replace("    return (fib", "    if n >= 13:\n        return 234\n    return (fib")
    compare(delayed + call + "print of (fib of 13)\n", "144\n234\n", no_plan)
    effect = "calls is 0\n" + FIB.replace("    if", "    calls += 1\n    if")
    compare(effect + call + "print of calls\n", "144\n465\n", no_plan)
    outward = "value is 0\n" + CHAIN.replace("local value", "value")
    compare(outward + "print of (sample of 8)\nprint of value\n", "142\n142\n", no_plan)
    reordered = MATCH.replace("drift + a + b + c", "drift + b + a + c")
    compare(reordered + "print of (sample of 8)\n", "142\n", no_plan)
    compare(FIB.replace("n - 2", "n - 3") + call, "13\n", no_plan)

    # Check that both spellings in the issue co-exist and share no state.
    plain = """define ways as:
    match n:
        case 0:
            return 0
        case 1:
            return 1
        case 2:
            return 2
        case _:
            local a is ways of (n - 1)
            local b is ways of (n - 2)
            local c is ways of (n - 3)
            return a + b + c
"""
    plain_chain = """define sample(n) as:
    local result is 0
    if n == 0:
        result is 0
    elif n == 1:
        result is 1
    elif n == 2:
        result is 2
    else:
        result is (sample of (n - 1)) + (sample of (n - 2)) + (sample of (n - 3))
    return result
"""
    compare(plain + plain_chain + "print of [ways of 20, sample of 20]\n",
            "[101902, 101902]\n", (2, 2, 36))

    # Overflow must reach the same handler. Smaller children can still succeed.
    overflow = FIB.replace("return (fib", "return 2147483647 * (fib")
    compare(overflow + """try:
    print of (fib of 4)
catch e:
    print of e.kind
""", "value\n", (1, None, None))
    compare(FIB + """try:
    print of (fib of 22)
catch e:
    print of e.kind
""", "limit\n", no_calls, flags=("--max-call-depth", "18"))

    # A cancellation that would fit if reassociated still overflows on
    # the third addition in source order. The last weight must not hide it.
    cancellation = """define big(n) as:
    if n == 0:
        return 2147483647
    elif n == 1:
        return 2147483647
    elif n == 2:
        return 2147483647
    elif n == 3:
        return 2147483647
    else:
        return 2147483647 * (big of (n - 1)) + 2147483647 * (big of (n - 2)) + 2147483647 * (big of (n - 3)) + (-2147483647) * (big of (n - 4))
try:
    print of (big of 4)
catch e:
    print of e.kind
"""
    compare(cancellation, "value\n", (1, None, 0))
    compare(FIB + call, "144\n", no_plan, EIGS_MAX_HEAP="67108864")
    sandbox = """code is "%s"
r is sandbox_run of [code, 100000, 10000000, 3000]
print of [r.ok, r.error.kind]
""" % (FIB + "return (fib of 14)\n").replace("\n", "\\n")
    compare(sandbox, '[false, "sandbox"]\n', no_plan)
    compare(FIB + "unobserved:\n    " + call, "144\n", no_calls)
    compare(FIB + call, "144\n", no_calls, EIGS_OBS_FORCE="1")
    compare(FIB + "x is 2\n" + call + "print of (what is x)\n", "144\n2\n", no_calls)

    # Only the per-process dictionary key in the tape header may differ.
    tape = path.with_suffix(".tape")
    header = rb"^(V [0-9]+ [^ \n]+ )[0-9a-f]{32}\n"
    run(FIB + call, "144\n", False, EIGS_TRACE=str(tape))
    recorded = tape.read_bytes()
    tape.unlink()
    stats = run(FIB + call, "144\n", True, EIGS_TRACE=str(tape))
    if stats[1:] != (0, 0) or not recorded.endswith(b"E\n") or recorded.count(b"\nL ") < 100:
        raise AssertionError(("short or accelerated trace", stats, len(recorded)))
    if re.sub(header, rb"\1\n", tape.read_bytes()) != re.sub(header, rb"\1\n", recorded):
        raise AssertionError("recurrence opt-in changed recorded execution")
    tape.write_bytes(recorded)
    compare(FIB + call, "144\n", no_calls, EIGS_REPLAY=str(tape))


for mode in ({}, {"EIGS_JIT_OFF": "1"}, {"EIGS_JIT_OFF": "0", "EIGS_JIT_ENTRY_THRESHOLD": "1"}):
    with tempfile.TemporaryDirectory() as tmp:
        check_cases(Path(tmp) / "recurrence.eigs", mode)
