#!/usr/bin/env python3
"""Share one formatter result across token, fixed-point and lint checks."""

from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess
import sys
import tempfile


def run(argv):
    return subprocess.run(argv, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          timeout=20)


def check(eigs, directory, item):
    path, doc = item
    failures = []
    before = run([eigs, "--dump-tokens", path])
    fmt = run([eigs, "--fmt", path])
    accepted = not before.returncode
    if not accepted:
        if not fmt.returncode or fmt.stdout:
            failures.append(f"TOKEN FAIL: {path}: lexer rejection was not preserved")
    elif fmt.returncode:
        failures.append(f"TOKEN FAIL: {path}: formatter exited {fmt.returncode}")

    # Lint and the lexer have different acceptance criteria. Never let
    # rejection by one silently shrink the other's population.
    lint = [eigs, "--lint", "--lint-level", "error"]
    corpus = not doc and not run([*lint, path]).returncode
    changed = False
    broken = []
    if fmt.returncode:
        if corpus or doc:
            broken.append(path.name + ":formatter-refused")
    else:
        with tempfile.TemporaryDirectory(dir=directory) as scratch:
            formatted = Path(scratch) / "formatted.eigs"
            formatted.write_bytes(fmt.stdout)
            if accepted:
                after = run([eigs, "--dump-tokens", formatted])
                if after.returncode or before.stdout != after.stdout:
                    a, b = before.stdout.splitlines(), after.stdout.splitlines()
                    at = next((n for n, pair in enumerate(zip(a, b), 1)
                               if pair[0] != pair[1]), min(len(a), len(b)) + 1)
                    failures.append(f"TOKEN FAIL: {path}: token stream differs at token {at}")
            if corpus:
                changed = path.read_bytes() != fmt.stdout
                if run([*lint, formatted]).returncode:
                    broken.append(path.name)
            if corpus or doc:
                twice = run([eigs, "--fmt", formatted])
                if twice.returncode or twice.stdout != fmt.stdout:
                    broken.append(path.name + ":not-fixed")
    return accepted, failures, corpus, changed, bool(fmt.returncode), broken


def main():
    eigs, root, doc_list = map(lambda arg: Path(arg).resolve(), sys.argv[1:4])
    files = [(path, False) for folder in ("examples", "lib", "tests")
             for path in sorted((root / folder).glob("*.eigs")) if path.is_file()]
    docs = [(Path(line), True) for line in doc_list.read_text().splitlines() if line.strip()]
    examined = refused = failures = 0
    corpus = changed = rejected = bad = 0
    broken = []
    with tempfile.TemporaryDirectory(prefix=".fmt-token-", dir=root) as temp:
        with ThreadPoolExecutor(max_workers=4) as pool:
            for i, result in enumerate(pool.map(lambda item: check(eigs, temp, item), files + docs)):
                accepted, errors, linted, different, failed, problems = result
                examined += accepted
                refused += not accepted
                failures += len(errors)
                for error in errors:
                    print(error)
                if i >= len(files):
                    bad += bool(problems)
                elif linted:
                    corpus += 1
                    changed += different
                    rejected += failed
                    broken.extend(problems)
    print(f"Formatter token equivalence: examined={examined} refused={refused} failures={failures}")
    print(f"Formatter corpus: examined={corpus} unchanged={corpus-changed-rejected} "
          f"changed={changed} refused={rejected} (reason: lexer rejection)")
    for problem in broken:
        print("CORPUS FAIL:", problem)
    print(f"docs={len(docs)} bad={bad} corpus={corpus} broken={len(broken)}")
    return bool(failures or broken or bad)


if __name__ == "__main__":
    sys.exit(main())
