#!/usr/bin/env python3
"""Compare the Linux HTTP transcripts for optional tools outside the merge-queue lanes."""

import argparse
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

TESTS = Path(__file__).resolve().parent
# (section, availability key, hidden tool, refuse symlink creation)
CASES = (
    ("45", "curl1-timeout0-symlink1", "timeout", False),
    ("45", "curl1-timeout0-symlink0", "timeout", True),
    ("45", "curl1-timeout1-symlink0", None, True),
    ("45a", "cc0-linux1", "cc", False),
)
QUEUE_KEYS = (
    "45_47.server.avail-curl1-timeout1-symlink1",
    "45a_47.server.avail-cc1-linux1",
    "45a_47.server.avail-cc1-linux0",  # macOS nightly, no LD_PRELOAD interposer
    "45b_47.server.avail-python1",
)


def run_case(tree, runner, case, slot):
    section, key, hidden, refuse_symlink = case
    work = tree / key
    work.mkdir()
    path = work / "bin"
    path.mkdir()
    # Preserve PATH precedence, including the CI compiler guard.
    linked = set()
    for directory in os.get_exec_path():
        if not os.path.isdir(directory):
            continue
        for entry in Path(directory).iterdir():
            if entry.name in linked or entry.name == hidden or not entry.is_file() or not os.access(entry, os.X_OK):
                continue
            (path / entry.name).symlink_to(entry.absolute())
            linked.add(entry.name)
    if refuse_symlink:
        ln = path / "ln"
        real_ln = os.readlink(ln)
        ln.unlink()
        ln.write_text('#!/bin/sh\n[ "$1" != -s ] || exit 1\nexec ' + shlex.quote(str(real_ln)) + ' "$@"\n')
        ln.chmod(0o755)

    # Use the real suite preamble, child exit ledger and epilogue, and run only
    # this block of the atomic HTTP group (its [45c] RSS gate takes minutes).
    block = re.search(r'^echo "\[' + section + r'/47\].*?^golden_end$', runner, re.M | re.S)
    if not block:
        raise ValueError(f"missing [{section}/47] golden block in the runner")
    script = work / "run.sh"
    first_section = runner.index('\necho "[')
    epilogue = runner.index('\necho "[99p]')
    script.write_text(runner[:first_section] + '\ngolden_variant || exit 1\n'
                      + block.group() + runner[epilogue:])
    # The suite truncates and unlinks its child ledger. Do not inherit a
    # parent runner's ledger or its tree-lock test rendezvous directory.
    env = dict(os.environ, PATH=str(path), TMPDIR=str(work), CHILD_LEDGER=str(work / "children"),
               UNDEFINED_COMMAND_LEDGER="", EIGS_LOCK_TEST_SEAMS="", EIGS_TEST_HTTP_PORT_SLOT=slot,
               EIGS_PLAN_TESTS_DIR=str(tree / "tests"), EIGS_PLAN_ACTIVE="1",
               EIGS_TREE_LOCK_HELD="1")  # private tree with a read-only binary
    result = subprocess.run(["bash", str(script)], env=env, stdout=subprocess.PIPE,
                            stderr=subprocess.STDOUT, text=True)
    stem = f"{section}_47.server.avail-{key}"
    files = {f"{stem}.{stream}" for stream in ("stdout", "stderr")}
    lines = result.stdout.splitlines()
    if sys.platform != "linux":
        # Only the missing pair should fail on a real non-Linux server host.
        want = {f"  FAIL: [{section}/47] {stream} has no golden file tests/golden/{stem}.{stream}"
                for stream in ("stdout", "stderr")}
        if result.returncode != 1 or {line for line in lines if line.lstrip().startswith("FAIL:")} != want:
            raise ValueError(f"{stem} exit {result.returncode}, expected missing files:\n{result.stdout}")
        return set()
    for stream in ("stdout", "stderr"):
        if f"  PASS: [{section}/47] {stream} matches tests/golden/{stem}.{stream}" not in lines or result.returncode:
            raise ValueError(f"{stem} exit {result.returncode}, expected both stream matches:\n{result.stdout}")
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", required=True)
    parser.parse_args()
    runner = (TESTS / "run_all_tests.sh").read_text()
    binary = Path(os.environ.get("EIGS", TESTS.parent / "src/eigenscript")).resolve(strict=True)
    cases = CASES if sys.platform == "linux" else (("45a", "cc0-linux0", "cc", False),)
    compared = set()
    with tempfile.TemporaryDirectory(prefix="eigs-server-goldens-") as scratch:
        tree = Path(scratch)
        shutil.copytree(TESTS, tree / "tests", symlinks=True)
        (tree / "src").mkdir()
        (tree / "src/eigenscript").symlink_to(binary)
        for name in ("tools", "lib"):
            (tree / name).symlink_to(TESTS.parent / name)
        with ThreadPoolExecutor(max_workers=len(cases)) as pool:
            futures = [pool.submit(run_case, tree, runner, case, f"{index}/{len(cases)}")
                       for index, case in enumerate(cases)]
            for future in futures:
                files = future.result()
                compared.update(files)
                if files:
                    print("PASS: matched " + ", ".join(sorted(files)))
    if sys.platform != "linux":
        print("SERVER_GOLDENS: non-Linux server rejected unavailable [45a] transcript")
        return
    covered = compared | {f"{key}.{stream}" for key in QUEUE_KEYS for stream in ("stdout", "stderr")}
    tracked = {p.name for p in (TESTS / "golden").glob("45*_47.server.avail-*")}
    if tracked != covered:
        raise ValueError(f"server golden coverage: untested={sorted(tracked - covered)}, missing={sorted(covered - tracked)}")
    print(f"SERVER_GOLDENS: {len(CASES)} cases, {len(compared)} streams matched; {len(covered)} files covered")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError) as exc:
        sys.exit(f"FAIL: {exc}")
