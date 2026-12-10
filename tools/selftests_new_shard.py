#!/usr/bin/env python3
"""Exercise the shard-addition recipe in docs/CI.md on a disposable checkout."""

import argparse
import ast
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile


def replace_once(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"expected one fixture edit site for {old!r}, found {text.count(old)}")
    return text.replace(old, new)


def copy_checkout(root, fixture):
    # Include staged and unstaged changes when run by a contributor, and omit
    # ignored builds. The driver uses the index to find its product population.
    paths = subprocess.check_output(
        ["git", "-c", "safe.directory=*", "ls-files", "-coz", "--exclude-standard"], cwd=root
    )
    for name in os.fsdecode(paths).split("\0"):
        src = root / name
        if name and (src.is_file() or src.is_symlink()):
            dest = fixture / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, dest, follow_symlinks=False)
    subprocess.run(["git", "init", "-q"], cwd=fixture, check=True)
    subprocess.run(["git", "add", "-f", "."], cwd=fixture, check=True)


def inventory_row(instruments, job):
    prefix = f"| `.github/workflows/ci.yml` job `{job}` |"
    return next(line for line in instruments.splitlines() if line.startswith(prefix))


def add_shards():
    driver = Path("tools/selftests.sh")
    source = driver.read_text()
    names = ast.literal_eval(re.search(r"^SHARD_NAMES = (.*)$", source, re.M)[1])
    mapping = ast.literal_eval(re.search(r"^SHARDS = (.*)$", source, re.M)[1])

    # Occupy both fixtures' first available probes. The generated name also
    # exercises digits and the two punctuation characters in the grammar.
    additions = []
    for name in ("plant", "planted", f"shard{len(names)}_a-b"):
        while name in names:
            name += "-x"
        additions.append(name)

    # Move real rows whose declared case counts can populate the inventory.
    rows = []
    for line in Path("tools/selftests.txt").read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        fields = line.split(" | ")
        if len(fields) != 3 or not fields[1].startswith("timeout ") or fields[2] == "-":
            continue
        command = fields[1]
        target = next(arg for arg in command.split() if arg.startswith(("bench/", "tools/", "tests/")))
        counts = [p["count"] for p in json.loads(fields[2]) if p["pattern"] == "^  PASS:"]
        if counts and target not in mapping:
            rows.append((target, command, counts[0]))
        if len(rows) == len(additions):
            break
    if len(rows) != len(additions):
        raise ValueError("too few rows with a pinned case count to exercise shard additions")

    ci_file = Path(".github/workflows/ci.yml")
    ci = ci_file.read_text()
    # The worker includes its internal comments, up to the blank line before
    # the next job or that job's introductory comment.
    template = re.search(r"^  gate-selftests-plants:\n.*?\n(?=\n  (?:#|\S))", ci, re.M | re.S)[0]
    env_line = re.search(r"^ +(\w+): \$\{\{ needs\.gate-selftests-plants\.result \}\}$", ci, re.M)
    plants_var = env_line[1]
    test_line = re.search(r'^ +test "\$' + plants_var + r'" = success .*$', ci, re.M)[0]
    gate = re.search(r"^  gate-selftests:\n(.*?)(?=^  \S|\Z)", ci, re.M | re.S)[0]
    needs_line = re.search(r"^    needs: \[.*\]$", gate, re.M)[0]
    instruments_file = Path("docs/INSTRUMENTS.md")
    instruments = instruments_file.read_text()
    inventory = inventory_row(instruments, "gate-selftests-plants")
    results = inventory_row(instruments, "gate-selftests")
    guide_file = Path("docs/CI.md")
    guide = guide_file.read_text()
    workers = []
    entries = []
    jobs = []
    for name, (target, command, count) in zip(additions, rows):
        mapping[target] = name
        # JOB, VAR and the visible job name are independent choices under
        # the recipe. Do not assume they are unused just because NAME is.
        suffix = f"fixture-{name}"
        while True:
            job = "gate-selftests-" + suffix
            var = suffix.upper().replace("-", "_") + "_RESULT"
            label = f"gate self-tests worker ({suffix})"
            if all(new not in ci for new in (job + ":", var + ":", label)):
                break
            suffix += "-x"
        jobs.append(job)
        worker = template.replace("gate-selftests-plants:", job + ":")
        worker = worker.replace("gate self-tests worker (phase2 plants)", label)
        worker = worker.replace("--shard plants", f"--shard {name}")
        worker = re.sub(r"      # The plant row .*\n      # .*\n", f"      # The moved row ({target}).\n", worker)
        workers.append(worker)
        new_env = env_line[0].replace(plants_var, var).replace("gate-selftests-plants", job)
        new_test = test_line.replace(plants_var, var).replace("gate self-tests worker (phase2 plants)", label)
        ci = replace_once(ci, env_line[0], env_line[0] + "\n" + new_env)
        ci = replace_once(ci, test_line, test_line + "\n" + new_test)
        entry = inventory.replace("gate-selftests-plants", job).replace("the plant row", "the moved row")
        entry = entry.replace("tools/phase2_plants.sh --selftest", command[command.index(target):])
        entries.append(re.sub(r"plants: [^|]+ \|", f"plants: {count} (the moved row's {count} declared cases) |", entry, count=1))
        classification = next(line for line in guide.splitlines() if line.startswith("| ") and "`gate self-tests worker (other rows)`" in line)
        expanded = classification.replace("`gate self-tests worker (other rows)`", f"`{label}`, `gate self-tests worker (other rows)`")
        guide = replace_once(guide, classification, expanded)

    source = re.sub(r"^SHARDS = .*$", "SHARDS = " + repr(mapping), source, flags=re.M)
    driver.write_text(re.sub(r"^SHARD_NAMES = .*$", "SHARD_NAMES = " + repr(names + tuple(additions)), source, flags=re.M))
    ci = replace_once(ci, needs_line, needs_line[:-1] + ", " + ", ".join(jobs) + "]")
    ci_file.write_text(replace_once(ci, template, template + "\n" + "\n".join(workers)))
    instruments = replace_once(instruments, inventory, "\n".join([inventory, *entries]))
    added_jobs = ", ".join(f"`{job}`" for job in jobs)
    expanded_results = replace_once(results, "`gate-selftests-plants`", f"`gate-selftests-plants`, {added_jobs}")
    instruments = replace_once(instruments, results, expanded_results)
    other = inventory_row(instruments, "gate-selftests-rows")
    total = sum(count for _, _, count in rows)
    revised = re.sub(r"plants: (\d+)", lambda m: f"plants: {int(m[1]) - total}", other, count=1)
    revised = replace_once(revised, "less the plant row's 66", f"less the plant row's 66 and the moved rows' {total}")
    instruments_file.write_text(replace_once(instruments, other, revised))
    guide_file.write_text(guide)
    return [(name, command) for name, (_, command, _) in zip(additions, rows)]


def selftest():
    root = Path(__file__).resolve().parents[1]
    with tempfile.TemporaryDirectory(prefix="selftests-new-shard-") as scratch:
        checkout = Path(scratch)
        copy_checkout(root, checkout)
        os.chdir(checkout)
        moved = add_shards()
        for args in (["tools/ci_tier_check.sh"], ["tools/ci_tier_check.sh", "--selftest"],
                     ["tools/selftests_selection_selftest.sh", "--selftest"]):
            result = subprocess.run(["bash", *args], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if result.returncode:
                raise ValueError(f"{' '.join(args)} returned {result.returncode}:\n{result.stdout}")
        for name, command in moved:
            listing = subprocess.check_output(
                ["bash", "tools/selftests.sh", "--all", "--list", "--shard", name], text=True
            )
            if [line for line in listing.splitlines() if not line.startswith("selftests: ")] != [command]:
                raise ValueError(f"expected {command!r} as the only row in {name}:\n{listing}")
            print(f"shard {name}: {command}")
        subprocess.run(["actionlint", "-shellcheck=", "-pyflakes=", ".github/workflows/ci.yml"], check=True)
        print("actionlint passed on the edited ci.yml")
        os.chdir(root)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true", required=True)
    parser.parse_args()
    print("PLAN: 1", flush=True)
    try:
        selftest()
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        raise SystemExit(f"  FAIL: documented shard additions: {error}")
    print("  PASS: documented shard additions")
