"""Compile the typed helper contracts, including rejected constant bounds."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parent.parent
cases = []
for rule in ("EXACT", "ROUND_CLAMP", "TRUNC_CHECKED"):
    for suffix, arguments in (("", "x, int, &out"), ("_RANGE", "x, int, 2, 6, &out")):
        cases.append((rule + suffix + " output type",
                      f"long out; return FLOAT_TO_INT_{rule}{suffix}({arguments});",
                      False, "out must have type"))
    for name, typ, lo, hi in (
        ("reversed", "int", "6", "2"),
        ("negative unsigned", "uint8_t", "-1", "6"),
        ("above max", "uint8_t", "0", "256"),
        ("negative unsigned64", "uint64_t", "-1", "UINT64_MAX"),
        ("signed64 above max", "int64_t", "0", "UINT64_MAX"),
        ("wide unsigned high", "uint64_t", "0", "((__int128)1 << 64)"),
        ("wide signed high", "int64_t", "0", "((__int128)1 << 64)"),
        ("wide signed low", "int64_t", "((__int128)INT64_MIN - ((__int128)1 << 64))", "0"),
        ("wide reversed negative", "int64_t", "INT64_MIN", "-((__int128)1 << 64)-1"),
        ("wide narrow high", "int", "0", "((__int128)1 << 64)"),
    ):
        cases.append((rule + " range " + name,
                      f"{typ} out; return FLOAT_TO_INT_{rule}_RANGE(x, {typ}, {lo}, {hi}, &out);",
                      False, "range requires"))
    for name, typ, lo, hi in (
        ("full signed64", "int64_t", "INT64_MIN", "INT64_MAX"),
        ("full unsigned64", "uint64_t", "0", "UINT64_MAX"),
        ("mixed signed bounds", "int64_t", "-1", "UINT64_C(6)"),
        ("wide valid bounds", "int64_t", "(__int128)INT64_MIN", "(__int128)INT64_MAX"),
    ):
        cases.append((rule + " " + name,
                      f"{typ} out; return FLOAT_TO_INT_{rule}_RANGE(x, {typ}, {lo}, {hi}, &out);",
                      True, ""))
cases.extend((
    ("BETWEEN low type", "int out; return FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, int, 0L, 6, &out);", False, "runtime bounds must have type"),
    ("BETWEEN high type", "int out; return FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, int, 0, 6L, &out);", False, "runtime bounds must have type"),
    ("BETWEEN output type", "long out; return FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(x, int, 0, 6, &out);", False, "out must have type"),
    ("nonconstant range", "int out, lo = x > 0; return FLOAT_TO_INT_EXACT_RANGE(x, int, lo, 6, &out);", False, "constant"),
))

failures = 0
flags = (root / "tools/werror_flags.txt").read_text().split()
with tempfile.TemporaryDirectory(prefix="eigs-float-int-types-") as scratch:
    source = Path(scratch) / "probe.c"
    for label, body, accepted, diagnostic in cases:
        source.write_text('#include "float_int.h"\nint f(double x) { ' + body + ' }\n')
        command = [*shlex.split(os.environ.get("CC", "cc")), *flags,
                   "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                   "-I" + str(root / "src"), "-fsyntax-only", str(source)]
        result = subprocess.run(command, capture_output=True, text=True)
        if ((result.returncode == 0) != accepted or
                (not accepted and diagnostic not in result.stderr)):
            failures += 1
            print(f"FAIL: {label}: compiler rc={result.returncode}\n{result.stdout}{result.stderr}")
print(f"float-int-types: checks={len(cases)} failures={failures}")
raise SystemExit(1 if failures else 0)
