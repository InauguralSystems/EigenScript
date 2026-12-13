#!/usr/bin/env python3
"""Replay the 74 unresolved single edits of #2434 on the working tree.

Run with no arguments for the full sweep, or pass specific issue IDs for
diagnosis. One scratch build, one vm.c edit at a time. The fast --selftest
checks anchors and verdicts without making every VM edit rebuild 74 times.
See tests/phase2/stall_edits.md for the equivalence arguments.
"""
import argparse
import csv
import json
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
VM = Path("src/vm.c")
CONTRACT = Path("tests/phase2/stall_contract.py")
sys.path.insert(0, str(ROOT / CONTRACT.parent))
from stall_contract import CASES  # noqa: E402

TIERS = {"off", "default", "osr", "trace"}


def mutate(source, edit):
    # Scope repeated statements (the two window scans in particular) to
    # their function. The L numbers in IDs refer only to the old sweep.
    name = re.escape(edit["function"])
    bodies = list(re.finditer(r"^[\w ]+\b" + name + r"\([^;{]*\) \{\n.*?^\}", source, re.M | re.S))
    if len(bodies) != 1:
        raise ValueError("expected one definition of " + name)
    body = bodies[0]
    # The exit path also clears this counter. Target the reset on a nonquiet step.
    prefix = r"(?<=} else {\n)" if name == "eigs_loop_stall_step_named" else ""
    old = re.compile(prefix + r"^([ \t]*)" + re.escape(edit["original"]) + r"$", re.M)
    changed, n = old.subn(lambda m: m[1] + edit["replacement"], body[0])
    if n != 1 or changed == body[0]:
        raise ValueError(edit["id"] + ": missing, ambiguous or unchanged statement")
    return source[:body.start()] + changed + source[body.end():]


def inventory(source):
    with (ROOT / "tools/stall_edits.tsv").open() as f:
        edits = list(csv.DictReader(f, delimiter="\t"))
    ids = {e["id"] for e in edits}
    same = {e["id"] for e in edits if e["witness"] == "equivalent"}
    proof_file = ROOT / CONTRACT.with_name("stall_edits.md")
    proofs = "\n".join(line.split("|")[1] for line in proof_file.read_text().splitlines()
                       if line.startswith("| `"))
    if len(ids) != 74 or len(edits) != 74 or len(same) != 29:
        raise ValueError("expected 74 distinct IDs including 29 equivalences")
    if set(re.findall(r"`([^`]+)`", proofs)) != same:
        raise ValueError("equivalence explanations disagree with the edit list")
    seen = {}
    for edit in edits:
        key = (edit["function"], edit["original"], edit["replacement"])
        if key in seen and {seen[key], edit["id"]} != {"c-extent+1", "CON-L127-d1a4c1"}:
            raise ValueError("duplicate mutation " + edit["id"])
        seen[key] = edit["id"]
        if edit["id"] not in same:
            case, _, kind = edit["witness"].partition(":")
            if case not in CASES or case == "alternating" or kind not in ("", "timeout", "signal"):
                raise ValueError("invalid witness for " + edit["id"])
        mutate(source, edit)
    return edits


def verdict(records, rc, witness, cases):
    # A build, lint or harness failure is never evidence of a kill.
    population = {(c, t) for c in cases for t in TIERS}
    if len(records) != len(population) or {(r["case"], r["tier"]) for r in records} != population:
        raise ValueError("incomplete case/tier population")
    failed = [r for r in records if not r["ok"]]
    if rc != int(bool(failed)):
        raise ValueError("contract status disagrees with measurements")
    if witness == "equivalent":
        return not failed
    case, _, kind = witness.partition(":")
    if len(failed) != len(TIERS) or any(r["case"] != case for r in failed):
        return False
    if kind == "timeout":
        return all(r["rc"] == 124 and r["stderr"] == "timeout" for r in failed)
    if kind == "signal":
        return all(r["rc"] == -signal.SIGSEGV for r in failed)
    return not kind and all(r["rc"] == 0 and isinstance(r["value"], list)
                            and len(r["value"]) == 4 and not r["stderr"] for r in failed)


def measure(tree, witness):
    subprocess.run(["make", "-s"], cwd=tree, check=True, stdout=subprocess.DEVNULL, timeout=1200)
    out = tree / "measurements.json"
    out.unlink(missing_ok=True)
    args = [sys.executable, str(CONTRACT), "build/release/eigenscript", "--out", str(out)]
    selected = CASES
    if witness != "equivalent":
        selected = {witness.split(":")[0], "alternating"}
        for case in sorted(selected):
            args.extend(["--case", case])
    result = subprocess.run(args, cwd=tree, capture_output=True, text=True, timeout=180)
    if result.stderr or " lint:" in result.stdout or not out.exists():
        raise ValueError(result.stdout + result.stderr)
    records = json.loads(out.read_text())
    if not verdict(records, result.returncode, witness, selected):
        print(result.stdout, file=sys.stderr)
        return False
    return True


def sweep(tree, edits):
    # Include uncommitted source and fixtures. Never use objects or leave
    # modified sources in the contributor's checkout.
    for path in ("src", "tools", "tests/phase2"):
        shutil.copytree(ROOT / path, tree / path, ignore=shutil.ignore_patterns(
            "__pycache__", "eigenscript", "*.o", "*.d"))
    for name in ("Makefile", "VERSION"):
        shutil.copy2(ROOT / name, tree)
    source = (tree / VM).read_text()
    if not measure(tree, "equivalent"):
        raise ValueError("unmodified build failed")
    print(f"baseline: {len(CASES) * len(TIERS)} passed", flush=True)
    failures = 0
    for edit in edits:
        (tree / VM).write_text(mutate(source, edit))
        # Force the rebuild even on a filesystem with coarse timestamps.
        (tree / "build/release/vm.o").unlink()
        ok = measure(tree, edit["witness"])
        failures += not ok
        print(edit["id"], edit["witness"], "PASS" if ok else "FAIL", flush=True)
    print(f"stall-sweep: examined={len(edits)} failures={failures}")
    return int(failures != 0)


def selftest(source, edits):
    print("stall-sweep: anchors=74")
    for text in (source.replace(edits[0]["original"], ""), source + source):
        try:
            mutate(text, edits[0])
        except ValueError:
            continue
        raise ValueError("bad anchor accepted")
    cases = {"quiet-above", "alternating"}
    rows = [dict(case=c, tier=t, ok=c == "alternating", rc=0, value=[100, "stalled", "", False],
                 stderr="") for c in cases for t in TIERS]
    if not verdict(rows, 1, "quiet-above", cases) or verdict(rows, 1, "equivalent", cases):
        raise ValueError("wrong verdict for a real mismatch")
    if verdict(rows, 1, "alternating", cases) or verdict(rows, 1, "quiet-above:timeout", cases):
        raise ValueError("wrong witness accepted")
    try:
        verdict(rows[1:], 1, "quiet-above", cases)
    except ValueError:
        print("stall-sweep: rejected missing and duplicate anchors, wrong witnesses and missing tiers")
        return 0
    raise ValueError("missing tier accepted")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("ids", nargs="*")
    args = parser.parse_args()
    source = (ROOT / VM).read_text()
    edits = inventory(source)
    if args.selftest:
        if args.ids:
            parser.error("--selftest takes no mutation IDs")
        return selftest(source, edits)
    if args.ids:
        edits = [e for e in edits if e["id"] in args.ids]
        if len(edits) != len(args.ids):
            parser.error("unknown or duplicate mutation ID")
    with tempfile.TemporaryDirectory(prefix="stall-sweep-") as tmp:
        return sweep(Path(tmp), edits)


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (ValueError, OSError, subprocess.SubprocessError) as error:
        sys.exit(f"stall-sweep: BROKEN: {error}")
