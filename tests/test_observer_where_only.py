"""#3248: short numeric histories, promotion and readers that require the past."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def run(source, **modes):
    path.write_text(source)
    env = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
    env.update(EIGS_STRICT="1", **modes)
    result = subprocess.run([sys.argv[1], path], env=env, text=True,
                            capture_output=True, timeout=15)
    if result.returncode or (result.stderr and "EIGS_ALLOC_STATS" not in modes):
        raise AssertionError((modes, result.returncode, result.stdout, result.stderr))
    return result.stdout, result.stderr


class WrongAnswer(AssertionError):
    pass


def check(source, expected, **modes):
    answer, stderr = run(source, **modes)
    if answer != expected:
        raise WrongAnswer(answer, expected, source, modes)
    return stderr


NAMES = 128


def peak(passes, late_reader=False, **modes):
    # Changing just the loop bound holds the bytecode and name count fixed.
    source = f"pass_idx is 0\nloop while pass_idx < {passes}:\n"
    source += "".join(f"    v{i} is {i} + pass_idx\n" for i in range(NAMES))
    source += "    pass_idx is pass_idx + 1\n"
    source += "".join(f"print of (where is v{i})\n" for i in range(NAMES))
    expected = "".join(f"{i + passes - 1}\n" for i in range(NAMES))
    if late_reader:
        # A single trajectory must keep its prefix without making every
        # other binding in this same unit pay for a full history.
        source += f"print of (trajectory of v{NAMES - 1}).values\n"
        expected += f"{list(range(NAMES - 1, NAMES - 1 + passes))}\n"
    stderr = check(source, expected, EIGS_JIT_OFF="1", EIGS_ALLOC_STATS="1", **modes)
    stats = re.fullmatch(r"eigs-alloc-stats: cumulative=\d+ live=0 peak=(\d+) tracked=0\n", stderr)
    if not stats:
        raise AssertionError(stderr)
    return int(stats[1])


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "where.eigs"
    tape = Path(tmp) / "where.tape"
    kinds = """x is 1
x is 9007199254740993
print of (where is x)
x is -0.0
print of (where is x)
x is 4.5
x is 9007199254740993
print of (where is x)
x is -0.0
print of (where is x)
"""
    expected = "9007199254740993\n-0.0\n" * 2
    history = """print of (trajectory of x).values
print of (trajectory of x).raw
print of (trajectory of x).exact
"""
    late = "x is 10\nx is 20\nx is 30\nprint of (where is x)\n" + history
    complete = "30\n[10, 20, 30]\n[10, 10]\n[true, true]\n"
    mixed = 'x is 1\nx is 2\nx is "a"\nprint of (where is x)\nx is 5\nprint of (where is x)\n'
    prefix = "x is 5\nx is 7\nprint of (where is x)\n"
    long_run = "x is 0\nloop while x < 25:\n    x is x + 1\nprint of (where is x)\n"
    for mode in ({}, {"EIGS_OBS_FORCE": "1"}):
        check(kinds, expected, **mode)
        check(late, complete, **mode)
        check(mixed, "0.0\n5\n", **mode)
        check(mixed + history, "0.0\n5\n[1, 2, 5]\n[1, 3]\n[true, true]\n", **mode)
        check(prefix + "print of (where is x at 1)\n", "7\n5\n", **mode)
        check(prefix + 'print of (eval of "why is x")\n', "7\n2\n", **mode)
        check(prefix + "define later() as:\n    return why is x\nprint of (later of [])\n",
              "7\n2\n", **mode)
        check("x is 1\n" * 11 + "print of (where is x)\nprint of converged  # lint: allow W016\n",
              "1\ntrue\n", **mode)
        for tier in ({"EIGS_JIT_OFF": "1"}, {"EIGS_JIT_OSR_THRESHOLD": "1"}):
            check(long_run, "25\n", **mode, **tier)
            check(long_run + "print of (trajectory of x).values\n",
                  f"25\n{list(range(15, 26))}\n", **mode, **tier)

    # Dropping just the first write fools a last-value check. Prove the
    # trajectory oracle rejects this control, even with the right last value.
    try:
        check(late.split("\n", 1)[1], complete)
    except WrongAnswer as error:
        if error.args[0] != "30\n[20, 30]\n[10]\n[true]\n":
            raise
    else:
        raise AssertionError("late reader accepted a missing first sample")
    check(kinds, expected, EIGS_TRACE=str(tape))
    check(kinds, expected, EIGS_REPLAY=str(tape), EIGS_REPLAY_STRICT="1", EIGS_OBS_FORCE="1")

    # Compare tracked bytes, not a noisy RSS or timing threshold. Require a
    # measurable full-window control and at least a halving of its growth.
    normal_peak, forced_peak = peak(3), peak(3, EIGS_OBS_FORCE="1")
    mixed_peak = peak(3, late_reader=True)
    first, first_full = peak(1), peak(1, EIGS_OBS_FORCE="1")
    normal = normal_peak - first
    forced = forced_peak - first_full
    print(f"where-only peak growth per name (1 to 3 writes) {normal / NAMES:.1f} B, "
          f"forced {forced / NAMES:.1f} B")
    # Moving the full allocation to write one would also flatten the slope.
    # Require at least a quarter of the baseline growth in net savings.
    saved = forced_peak - max(normal_peak, mixed_peak)
    if forced < 256 * NAMES or 2 * normal > forced or 4 * saved < forced:
        raise AssertionError((normal, forced, normal_peak, mixed_peak, forced_peak))

    # No separate per-constant mask on a one-write program. Promotion must
    # also fit within the full arm's peak. Allow fixed bookkeeping noise.
    fifth, fifth_full = peak(5), peak(5, EIGS_OBS_FORCE="1")
    if first > first_full + 128 or fifth > fifth_full + 128:
        raise AssertionError((first, first_full, fifth, fifth_full))
