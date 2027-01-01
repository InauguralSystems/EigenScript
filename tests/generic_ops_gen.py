#!/usr/bin/env python3
"""[70g1] fixed cross-product claims (seeded extension in test_generic_ops.c).

On a pair of doubles the interpreter compares inline (src/vm.c GENERIC_CMP).
The program oracle therefore cannot see a fault confined to the export's
double/double branch for ==, !=, <, <=, > or >=. Only the C rows invoke that
export on those operands. This also applies to the two-small-integer branch.

Operands P are the 50 below: every ordered pair times 17 binary operators,
plus three unary operators (42,650 cases).  The four program rows exercise P
in module, function and loop shape, with strict unset/0/1, in the JIT-off,
default, hot and hot-forced-OSR tiers.  Printed value, type and ``str of``, or
error kind, line and message, equal the recorded output described below.

The six fixed C rows exercise P through ``eigs_op_binary`` and ``eigs_op_unary``
against ``eigs_eval_string``, strict unset/0/1, in default and OSR tiers.
Value, kind and printed form, or error kind and the message after its first
``: ``, are equal.

The section verdict requires every fixed C row to print exactly ``examined=42650``;
any other count fails, as does a C test which does not build.

Closed claims table (inputs; rows made red by the corresponding reviewed
plant):

1. string ``+`` order (string pairs; program 4)
2. signed int ``%`` (int pairs; program 4)
3. list ``+`` hint (list/non-string pairs; program 4)
4. flooring int ``//`` (int pairs; program 4)
5. flooring float ``//`` (float/mixed pairs; program 4)
6. flooring float ``%`` (float/mixed pairs; program 4)
7. error line (erroring cases; program 4)
8. exact int comparisons (the listed edge pairs; program 4)
9. int/NaN ``!=`` (int/NaN pairs; program 4)
10. bytewise string ``==`` (string pairs; program 4)
11. bool ``==`` (bool pairs; program 4)
12. small-int ``~`` (small ints; C 6 only)
13. ``|`` (C int pairs/program integral-float pairs; all 10)
14. INT64_MIN unary ``-`` raises (that operand; program 4)
15. int-zero ``//`` and ``%`` raise (int/zero; program 4)
16a. VM-path integer arithmetic overflow raises (INT64 edges; program 4)
16b. export-path integer arithmetic overflow raises (INT64 edges; C 6 only)
17. NaN results raise under strict 1 only (NaN-producing pairs; program 4)
18a. shared equality exact-number branch (SMI/exact pairs; all 10)
18b. shared equality float fallback (float pairs; C 6 only)
18c. ``values_equal_op`` bool tail (bool pairs; program 4)
19. the examined count is checked (section FAIL)
20. a C build failure is red (section FAIL)
21. shared ordered string byte order (string pairs; program 4)
22. unordered ordered comparisons are false (int/NaN and float/NaN; all 10)
23. leaf evaluator float ``+`` (float pairs in function shape; program 4)
24. shared exact-number ordering (mixed/exact pairs and C SMIs; all 10)

Not claimed:
- Any value, size or nesting not in P: strings other than "", a, abc, b, 1;
  the listed lists and dicts; one zero-filled 2-cell buffer; no shaped buffers;
  one function.
- Negative pairs of distinct ints with one double value (P has none).
- The VM's small-int ~ arm: the program rows do not reach it; C rows hold it.
- A lane whose suite binary is not a make variant.
- Code both paths reach is compared with itself by C rows: generic_equality,
  ordered_comparison (the shared ordered comparison),
  vm_number_compare, values_equal_op, vm_int_arith, vm_int_mod, eigs_math_result,
  slot_truthy, vm_bit_operand, and eigs_bit_shift. Program rows hold those.
- The sign and payload of NaN results (every NaN prints ``nan``).
- Whether the C rows' OSR tier compiles (its expression has no loop).
- The direct export's error line, math_flags, an invalid op number, and the
  value returned after an error.
- The leaf evaluator outside function-shape float ``+``, ``-`` and ``*``;
  row 23 plants ``+`` alone.
- Speed (the bench gate holds it).

The compressed answers were recorded from the release binary at 9f2a3f20 with
EIGS_JIT_OFF=1. Relative to c35118f9, only rejected bitwise operands'
float spellings changed (#2489). ``--write`` is deliberately an explicit
review operation; normal suite runs only use ``--check``.
"""
import argparse
import gzip
import json
import os
import pathlib
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from sanitizer_diagnostic import hard_diagnostic

HERE = pathlib.Path(__file__).resolve().parent
ORACLE = HERE / "generic_ops_expected.json.gz"
OPERANDS = [
    "0", "1", "-1", "7", "-3", "2", "63", "64", "-64",
    "140737488355327", "140737488355328", "-140737488355328", "-140737488355329",
    "9007199254740993", "9223372036854775807", "(-9223372036854775807 - 1)",
    "0.0", "(-0.0)", "2.5", "-2.5", "3.0", "-7.0", "1e308", "5e-324", "1e20",
    "9007199254740992.0", "9223372036854775808.0",
    "(f64_from_bits of 9221120237041090560)", "(f64_from_bits of 9218868437227405312)",
    "(f64_from_bits of -4503599627370496)", "true", "false", "null", '""', '"a"',
    '"abc"', '"b"', "[1, 2]", "[]", '{"a": 1}', "{}", "(buffer of 2)", "fnv",
    # Review-round additions: heterogeneous/nested containers, a multi-key
    # dict, digit text, and explicit signed integer and floating divisors.
    '[1, "a"]', "[[1], [2]]", '{"a": 1, "b": 2}', '"1"',
    # Distinct ints that round to the same double (2^53 and 2^53 + 1;
    # 2^63 - 2 and 2^63 - 1): an int pair compared as
    # doubles answers wrong only on such a pair (plant D, round 6).
    "9007199254740992", "-9007199254740993", "9223372036854775806",
]
BIN = ["+", "-", "*", "/", "//", "%", "&", "|", "^", "<<", ">>", "==", "!=", "<", ">", "<=", ">="]
UN = ["-", "not", "~"]
STATES = ("unset", "0", "1")
SHAPES = ("module", "fn", "loop")

def setup():
    return "define fnv(x) as:\n    return x\nvals is [" + ", ".join(OPERANDS) + "]\n"

def emit(indent, tag, expr):
    return (f'{indent}try:\n{indent}    r is {expr}\n'
            f'{indent}    print of [{tag}, "OK", r, type of r, str of r]\n'
            f'{indent}catch e:\n{indent}    print of [{tag}, "ERR", e.kind, e.line, e.message]\n')

def program(shape):
    s, n = setup(), len(OPERANDS)
    if shape == "module":
        for i in range(n):
            s += f"v{i} is vals[{i}]\n"
        for op in BIN:
            for i in range(n):
                for j in range(n):
                    s += emit("", f'"b {op} {i} {j}"', f"v{i} {op} v{j}")
        for op in UN:
            for i in range(n):
                s += emit("", f'"u {op} {i}"', f"{op} v{i}")
        return s
    if shape == "fn":
        for k, op in enumerate(BIN):
            s += f"define op{k}(x, y) as:\n    return x {op} y\n"
        for k, op in enumerate(UN):
            s += f"define un{k}(x) as:\n    return {op} x\n"
    # A complete cross-product gives each operator site thousands of trips,
    # enough for the hot and OSR tiers to compile it.
    s += "for rep in range of 1:\n"
    for k, op in enumerate(BIN):
        s += f"    for i in range of {n}:\n        for j in range of {n}:\n"
        expr = f"op{k} of [vals[i], vals[j]]" if shape == "fn" else f"vals[i] {op} vals[j]"
        s += emit("            ", f'["b {op}", i, j]', expr)
    for k, op in enumerate(UN):
        s += f"    for i in range of {n}:\n"
        expr = f"un{k} of [vals[i]]" if shape == "fn" else f"{op} vals[i]"
        s += emit("        ", f'["u {op}", i]', expr)
    return s

def run(binary, shape, state, path):
    env = os.environ.copy(); env.pop("EIGS_STRICT", None)
    if state != "unset": env["EIGS_STRICT"] = state
    p = subprocess.run([binary, path], env=env, text=True, capture_output=True)
    if hard_diagnostic(p.stdout + p.stderr):
        raise SystemExit(f"{shape}/{state}: sanitizer report (exit {p.returncode}): {p.stderr[:2000]}")
    if p.returncode:
        raise SystemExit(f"{shape}/{state}: binary exited {p.returncode}: {p.stderr[-2000:]}")
    return p.stdout

def sanitizer_build(binary):
    """True when the binary carries a sanitizer runtime (its init symbol)."""
    with open(binary, "rb") as f:
        data = f.read()
    return any(sym in data for sym in (b"__asan_init", b"__tsan_init", b"__msan_init"))

SANITIZER_PROGRAM_BYTES = 5 * 2**29  # 2.5 GiB per sanitizer program
RELEASE_PROGRAM_BYTES = 640 * 2**20  # >400 MiB per VM plus source/output (#3457)

def mem_available():
    """MemAvailable in bytes, or None where /proc/meminfo has no such line."""
    try:
        with open("/proc/meminfo") as f:
            for line in f:
                if line.startswith("MemAvailable:"):
                    return int(line.split()[1]) * 1024
    except OSError:
        pass  # An unreadable meminfo file selects one sanitizer worker.
    return None

def job_limit(membership=pathlib.Path("/proc/self/cgroup"), root=pathlib.Path("/sys/fs/cgroup")):
    """Smallest visible cgroup v2 throttle or hard limit, in bytes."""
    try:
        entry = next((line[4:] for line in membership.read_text().splitlines()
                      if line.startswith("0::/")), None)
    except (OSError, UnicodeError):
        return None
    if entry is None:
        return None
    relative = pathlib.PurePosixPath(entry)
    # A namespace can hide part of the hierarchy. Stay within the mount.
    node = root if relative.is_absolute() or ".." in relative.parts else root / relative
    limits = []
    while True:
        for name in ("memory.high", "memory.max"):
            try:
                value = (node / name).read_text().strip()
            except (OSError, UnicodeError):
                continue
            if value.isdecimal():  # "max" is unlimited
                limits.append(int(value))
        if node == root:
            return min(limits, default=None)
        node = node.parent

def collect(binary):
    keys = [(shape, state) for shape in SHAPES for state in STATES]
    # /proc/meminfo can describe a much larger host than our job. Size only
    # the pool, keeping the complete matrix even under a tight limit.
    host, job = mem_available(), job_limit()
    sanitized = sanitizer_build(binary)
    per_worker = SANITIZER_PROGRAM_BYTES if sanitized else RELEASE_PROGRAM_BYTES
    available = min((n for n in (host, job) if n is not None), default=None)
    if available is None or (sanitized and host is None):
        worker_count = 1 if sanitized else 3
    else:
        worker_count = max(1, min(3, available // per_worker))
    print(f"generic operator workers={worker_count} MemAvailable={host} job_limit={job}",
          file=sys.stderr, flush=True)
    with tempfile.TemporaryDirectory() as directory:
        # Strict states read identical source and have separate VMs.
        paths = {shape: pathlib.Path(directory) / f"{shape}.eigs" for shape in SHAPES}
        for shape, path in paths.items():
            path.write_text(program(shape))
        with ThreadPoolExecutor(max_workers=worker_count) as pool:
            raw = dict(zip(keys, pool.map(lambda key: run(binary, *key, paths[key[0]]), keys)))
    # Alias identical strict-state streams rather than storing them repeatedly.
    streams, refs = [], {}
    for key, output in raw.items():
        try: index = streams.index(output)
        except ValueError: streams.append(output); index = len(streams) - 1
        refs["/".join(key)] = index
    return {"operands": OPERANDS, "operators": BIN + UN, "refs": refs, "streams": streams}

def first_difference(want, got):
    a, b = want.splitlines(), got.splitlines()
    for i in range(max(len(a), len(b))):
        x = a[i] if i < len(a) else "<missing>"; y = b[i] if i < len(b) else "<missing>"
        if x != y: return i + 1, x, y
    return 0, "", ""

def main():
    ap = argparse.ArgumentParser()
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--write", metavar="BASE_BINARY")
    mode.add_argument("--check", metavar="BINARY")
    mode.add_argument("--emit-c-header", metavar="PATH")
    args = ap.parse_args()
    if args.emit_c_header:
        out = pathlib.Path(args.emit_c_header)
        lines = ["/* Generated by tests/generic_ops_gen.py; do not edit. */",
                 "static const char *generic_operands[] = {"]
        lines.extend("    " + json.dumps(value) + "," for value in OPERANDS)
        lines.extend(["};", "#define GENERIC_OPERAND_COUNT (sizeof generic_operands / sizeof generic_operands[0])", ""])
        out.write_text("\n".join(lines))
        print(f"PASS: wrote {out} operands={len(OPERANDS)}")
        return
    binary = str(pathlib.Path(args.write or args.check).resolve())
    got = collect(binary)
    if args.write:
        with gzip.open(ORACLE, "wt", encoding="utf-8", compresslevel=9) as f:
            json.dump(got, f, separators=(",", ":"), sort_keys=True)
        print(f"PASS: wrote {ORACLE} ({ORACLE.stat().st_size} bytes)")
        return
    with gzip.open(ORACLE, "rt", encoding="utf-8") as f: want = json.load(f)
    cases = len(BIN) * len(OPERANDS) ** 2 + len(UN) * len(OPERANDS)
    for shape in SHAPES:
        for state in STATES:
            expected = want["streams"][want["refs"][f"{shape}/{state}"]]
            actual = got["streams"][got["refs"][f"{shape}/{state}"]]
            if actual != expected:
                line, old, new = first_difference(expected, actual)
                raise SystemExit(f"FAIL: {shape} strict={state} first differing case line {line}\n  main: {old}\n  candidate: {new}")
            print(f"PASS: generic operator cross-product shape={shape} strict={state} cases={cases}")

if __name__ == "__main__": main()
