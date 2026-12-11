#!/usr/bin/env python3
"""Black-box controls for the Make 3.81 database comparison (#2456)."""
import argparse
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

TOOLS = Path(__file__).resolve().parents[1] / "tools"
GATE = TOOLS / "make381_check.py"
CURRENT = shutil.which("make")
CLEAN = """ifeq (a:b,!=)
endif
CHECK := $(shell [ a != b ] && echo t)
plant-target: ; @Q=1
	@if [ "a:b" != "c" ]; then printf recipe; fi
ifneq ($(origin EIGS_TREE_LOCK_HELD),environment)
$(error lock marker must come from the environment)
endif
ifneq ($(EIGS_TREE_LOCK_HELD),1)
$(error missing lock marker)
endif
ifneq ($(origin MAKE381_TEST_LEAK),undefined)
$(error caller environment leaked into make)
endif
"""


def run(root, *opts, **env):
    return subprocess.run([sys.executable, str(GATE), "--root", str(root), *opts],
                          cwd=root, env={**os.environ, "MAKE381_TEST_LEAK": "1", **env},
                          stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, timeout=15)


def check(name, process, status, *messages):
    if process.returncode != status or any(msg not in process.stdout for msg in messages):
        raise RuntimeError(f"{name}: expected exit {status} and {messages!r}; "
                           f"got exit {process.returncode}\n{process.stdout}")
    print(f"PASS: {name}")


def track(root, *files):
    subprocess.run(["git", "add", "--", *files], cwd=root, check=True)


def exercise(root):
    subprocess.run(["git", "init", "-q"], cwd=root, check=True)
    main = root / "Makefile"
    main.write_text(CLEAN)
    include = root / "nested"
    include.mkdir()
    (include / "makefile").write_text("include Makefile\n")
    track(root, "Makefile", "nested/makefile")
    # A file outside the index must not enter the gate's population.
    (root / "untracked.mk").write_text("endif\n")
    clean = run(root)
    if "SKIPPED" in clean.stdout and clean.returncode == 0 and os.environ.get("CI") != "true":
        print(clean.stdout, end="")
        print("make381-db-controls: SKIPPED")
        return

    check("valid recipes and conditionals; fixed make environment", clean, 0,
          "makefiles listed 2, read 2")

    third = include / "third.mk"
    third.write_text("THIRD != printf a\n")
    track(root, "nested/third.mk")
    check("new tracked makefile and assignment containing !", run(root), 1,
          "nested/third.mk:1: THIRD: 3.81 <absent> | current recursive 'a'",
          "nested/third.mk:1: THIRD !: 3.81 recursive 'printf a' | current <absent>",
          "makefiles listed 3, read 3")

    third.write_text("F = a\nF ::= a\n")
    check("same value, different flavour and line", run(root), 1,
          "nested/third.mk:2: F: 3.81 recursive 'a' | current simple 'a' (3.81 line 1)")
    third.write_text("SORTED := $(sort b#x a)\n")
    check("one make stops and a database difference is reported", run(root), 1,
          "only 3.81 make stops", "unterminated call to function 'sort'",
          "nested/third.mk:1: SORTED: 3.81 <absent> | current simple 'a b#x'")
    third.write_text("endif\n")
    check("both makes stop", run(root), 2,
          "both makes stop", "3.81: nested/third.mk:1:", "current: nested/third.mk:1:",
          "makefiles listed 3, read 2")
    third.write_text("ifeq ($(UNAME_S),Darwin)\nDARWIN ::= a\nendif\n")
    check("requested platform on make command lines", run(root, "--define", "UNAME_S=Darwin"), 1,
          "nested/third.mk:2: DARWIN: 3.81 <absent> | current simple 'a'")

    version = subprocess.check_output([CURRENT, "--version"], text=True).splitlines()[0]
    # A second line can look like a target declaration in the Files table.
    # Only the scoped assignments expand MAKE_VERSION; TEMPLATE stays recursive.
    multiline = ("define TEMPLATE\nfirst\nSECOND\nendef\n"
                 "multi: X := $(TEMPLATE)\n%.out: Y := $(TEMPLATE)\n")
    third.write_text(multiline.replace("SECOND", "second"))
    check("equal multiline target and pattern variables", run(root), 0,
          "makefiles listed 3, read 3")
    third.write_text(multiline.replace("SECOND", "version: $(MAKE_VERSION)"))
    current_number = version.split()[2]
    values = (r"3.81 simple 'first\nversion: 3.81' | "
              rf"current simple 'first\nversion: {current_number}'")
    check("target-like second line differs in both scoped variables", run(root), 1,
          f"nested/third.mk:5: multi: X: {values}",
          f"nested/third.mk:6: %.out: Y: {values}", "2 difference(s)")
    third.write_text("")

    broken = root / "make-unknown-origin"
    broken.write_text(f"""#!{sys.executable}
import subprocess, sys
result = subprocess.run([{CURRENT!r}, *sys.argv[1:]], stdout=subprocess.PIPE)
sys.stdout.buffer.write(result.stdout.replace(b'# Variables\\n',
    b"# Variables\\n# frobnicated (from 'Makefile', line 1)\\nZZ := 1\\n", 1))
sys.exit(result.returncode)
""")
    broken.chmod(0o755)
    check("unknown database origin", run(root, "--make4", str(broken)), 2,
          "# frobnicated (from 'Makefile', line 1)")

    for missing, detail in [(str(root / "absent"), "absent"), (CURRENT, version)]:
        for ci, expected in [("false", 0), ("true", 2)]:
            check(f"missing 3.81 ({detail}, CI={ci})",
                  run(root, MAKE381=missing, CI=ci), expected, "SKIPPED", detail)

    corpus = json.loads((TOOLS / "make381_cases.json").read_text())
    case = next(row for row in corpus["cases"] if row["name"] == "private-colon-colon")
    fixture = root / "case.json"
    case["expect"] = "clean"
    fixture.write_text(json.dumps({"cases": [case]}))
    check("wrong expectation", run(root, "--cases", str(fixture)), 1, case["name"])
    del case["expect"]
    fixture.write_text(json.dumps({"cases": [case]}))
    check("missing expectation", run(root, "--cases", str(fixture)), 2, case["name"])
    print("make381-db-controls: PASS")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", required=True)
    parser.parse_args()
    with tempfile.TemporaryDirectory() as dirname:
        exercise(Path(dirname))


if __name__ == "__main__":
    main()
