"""Integer oracle for products and gradients (#2947), exact conversion (#2484)."""
import json
import sys
import tempfile
from fractions import Fraction
from itertools import product
from pathlib import Path

from nonfinite_math import Runner, TIERS, NF

A = [[1,1,-2,0,2],[1,1,0,1,0],[2,-1,2,-1,0],[-1,-2,2,0,2],[2,-1,0,-2,-2]]
B = [[0,1,2,-2,0],[1,0,2,-1,2],[1,1,2,0,-2],[2,-2,-2,1,-2],[2,1,0,-1,0]]
letters = dict(A=A, B=B, At=list(zip(*A)), Bt=list(zip(*B)))
transpose = dict(A="At", At="A", B="Bt", Bt="B")


def flat(matrix):
    return [x for row in matrix for x in row]


def oracle():
    answers = {"I": [int(i == j) for i in range(5) for j in range(5)]}
    answers.update({name: flat(m) for name, m in letters.items()})
    for x, y in product(letters, repeat=2):
        answers[x+y] = [sum(a*b for a, b in zip(r, c))
                        for r in letters[x] for c in zip(*letters[y])]
    # Exact elimination also proves uniqueness of a match.
    basis = {}
    for row in answers.values():
        v = list(map(Fraction, row))
        for k, pivot in basis.items():
            v = [a - v[k]*b for a, b in zip(v, pivot)]
        if any(v):
            k = next(i for i, a in enumerate(v) if a)
            basis[k] = [a/v[k] for a in v]
    if len(basis) != 21:
        raise ValueError(f"rank {len(basis)}, expected 21")
    return answers


def diagnose(answers, expected, actual):
    for name, row in answers.items():
        if actual == row:
            return "" if name == expected else f"expected {expected}, got {name}"
    if len(actual) != 25:
        return f"expected 25 cells, got {len(actual)}"
    for k, (a, b) in enumerate(zip(answers[expected], actual)):
        if a != b:
            return f"expected {expected}[{k//5},{k%5}] = {a}, got {b}"


def matrices(runner):
    answers = oracle()
    src = ["import autograd", "define show_buf(m) as:",
           "    print of [shape of m, [m[i] for i in range of 25]]"]
    cases = []
    for name, m in letters.items():
        src += [f"{name} is {json.dumps(m)}",
                f"b{name} is reshape of [buf_from_list of {flat(m)}, 5, 5]"]
    for prefix, (x, y) in product(("", "b"), product(letters, repeat=2)):
        for fn, l, r in [("matmul", x, y), ("matmul_at", transpose[x], y),
                         ("matmul_bt", x, transpose[y])]:
            call = f"{fn} of [{prefix}{l}, {prefix}{r}]"
            cases.append((call, x+y, bool(prefix)))
            src.append(f"show_buf of ({call})" if prefix else f"print of ({call})")
    for g in letters:
        src += ["t is autograd.ag_tape of []",
                "lhs is autograd.ag_leaf of [t, bA]",
                "rhs is autograd.ag_leaf of [t, bB]",
                "out is autograd.ag_matmul of [t, lhs, rhs]",
                f"weighted is autograd.ag_mul of [t, out, autograd.ag_const of [t, b{g}]]",
                "autograd.ag_backward of [t, autograd.ag_sum of [t, weighted]]",
                "show_buf of (autograd.ag_grad of lhs)",
                "show_buf of (autograd.ag_grad of rhs)"]
        cases.extend([(f"dA G={g}", g+"Bt", True), (f"dB G={g}", "At"+g, True)])
    for tier in ("default", "off"):
        ok, output, _ = runner.run("\n".join(src)+"\n", tier=tier)
        lines = output.splitlines()
        if not ok or len(lines) != 104:
            raise ValueError(output[:500])
        for (label, name, buf), line in zip(cases, lines):
            m = json.loads(line)
            if buf:
                shape, cells = m
            else:
                shape, cells = [len(m), len(m[0])], flat(m)
            error = diagnose(answers, name, cells)
            if shape != [5, 5] or error:
                raise ValueError(f"{tier} {label} {shape}: {error}")
    print("PASS: rank 21, 96 products and 8 gradients per tier (default and off)")


def conversions(runner):
    values = ["10", "10.0", "-9223372036854775808.0", "10.5", "1e19",
              "9223372036854775808.0"] + [f"f64_from_bits of {bits}" for bits in NF.values()]
    inputs = values + ['"10"', 'true', 'null', '[1]']
    src = """for x in [INPUTS]:
    try:
        v is to_int of x
        print of [num_type of v, v]
    catch err:
        print of [err.kind, err.line, err.message]
    try:
        print of (bit_or of [x, 0])
    catch err:
        print of err.kind
try:
    print of (f64_from_bytes of ([63, 240, 0, 0, 0, 0, 0, "x"]))
catch err:
    print of [err.kind, err.message]
""".replace("INPUTS", ", ".join(inputs))
    for tier, state in product(TIERS, (None, "0", "1")):
        ok, output, _ = runner.run(src, state, tier)
        lines = output.splitlines()
        if not ok or len(lines) != 2*len(inputs)+1:
            raise ValueError(output)
        for i, x in enumerate(inputs):
            got, bit = json.loads(lines[2*i]), lines[2*i+1]
            if i < 3:
                want = [10, 10, -(2**63)][i]
                valid = got == ["int", want] and bit == str(want)
            elif i < len(values):
                valid = (got[:2] == ["value", 3] and bit == "value"
                         and got[2].startswith("'to_int': number ")
                         and got[2].endswith(" has no integer representation"))
            else:
                valid = got[:2] == ["type_mismatch", 3]
            if not valid:
                raise ValueError((tier, state, x, got, bit))
        if json.loads(lines[-1]) != ["type_mismatch", "f64_from_bytes: expected a number, got str"]:
            raise ValueError(lines[-1])
    print("PASS: exact conversion and byte guards across four tiers and three modes")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        runner = Runner(sys.argv[1], Path(directory))
        matrices(runner)
        conversions(runner)
