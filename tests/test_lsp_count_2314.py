#!/usr/bin/env python3
"""Exercise the LSP count and prerequisite checks through both wrappers (#2314)."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

TESTS = Path(__file__).resolve().parent
RELEASE = "test_lsp.sh"
SANITIZED = "test_lsp_asan.sh"


def stub(path, command):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text("#!/bin/sh\n" + command + "\n")
    path.chmod(0o755)


def check_wrappers(root):
    print("PLAN: 13")
    scripts = root / "tests"
    scripts.mkdir()
    for name in (RELEASE, SANITIZED, "aux_binary.sh"):
        shutil.copy(TESTS / name, scripts)
    # The wrappers and the Python entry point are real. No builds or RPC
    # requests are needed to exercise the paths up to the first check.
    commands = root / "bin"
    stub(commands / "make", "exit 0")
    stub(commands / "nm", "echo __asan_init")
    for name in ("dirname", "grep"):
        (commands / name).symlink_to(shutil.which(name))
    src = root / "src"
    src.mkdir()
    failures = []

    def expect(wrapper, case, rc, marker, **variables):
        env = dict(os.environ, PATH=str(commands), CI="", GITHUB_ACTIONS="",
                   LSP_ASAN_VARIANT="asan-server")
        env.update(variables)
        run = subprocess.run([shutil.which("bash"), scripts / wrapper], cwd=src,
                             env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             text=True, timeout=5)
        label = f"{wrapper} {case}"
        if (run.returncode != rc or marker not in run.stdout or
                (rc and "SKIP:" in run.stdout) or (not rc and "FAIL:" in run.stdout)):
            failures.append(label)
            print(f"FAIL: {label} rc={run.returncode}\n{run.stdout}")
        else:
            print(f"PASS: {label}")

    expect(RELEASE, "no local Python", 0, "SKIP: python3")
    expect(RELEASE, "no hosted Python", 1, "FAIL: python3", GITHUB_ACTIONS="true")
    expect(SANITIZED, "no Python", 1, "FAIL: python3")
    (commands / "python3").symlink_to(sys.executable)
    expect(RELEASE, "no local binary", 0, "SKIP: eigenlsp")
    expect(RELEASE, "no CI binary", 1, "FAIL: eigenlsp", CI="true")

    stub(src / "eigenlsp", "exit 1")
    for variant in ("release", "asan-server"):
        stub(root / "build" / variant / "test_lsp_arming",
             "echo 'lsp arming: 58 passed, 0 failed' >&2")
    source = (TESTS / "test_lsp.py").read_text()
    start = '    print("=== LSP Behavioral Tests ===")\n'
    if source.count(start) != 1:
        raise RuntimeError("cannot plant early return after arming")
    summary = ('    print("Results: %d passed, %d failed" % (PASS, FAIL))\n'
               '    return 1 if FAIL else 0\n')
    complete = '    for _ in range(EXPECTED_CHECKS - 1): check("fixture", True)\n'
    for case, code, rc, marker in (
        ("truncated after arming", summary, 1, "FAIL: LSP check count 1,"),
        ("early exit", "    sys.exit(0)\n", 1, "FAIL: LSP check count 1,"),
        ("complete", complete + summary, 0, "Results:"),
        ("one too many", complete + '    check("extra", True)\n' + summary,
         1, "FAIL: LSP check count"),
    ):
        (scripts / "test_lsp.py").write_text(source.replace(start, start + code))
        for wrapper in (RELEASE, SANITIZED):
            expect(wrapper, case, rc, marker, CI="true")
    return int(bool(failures))


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        sys.exit(check_wrappers(Path(directory)))
