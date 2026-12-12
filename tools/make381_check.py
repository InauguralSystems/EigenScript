#!/usr/bin/env python3
"""Check tracked makefiles against GNU Make 3.81 (#2456, #2472).

Compare the variables the two makes read before expanding a goal's recipe.
This covers assignments reached by a top-level eval. It does not exercise
deferred recipes, untaken conditions, or differences in how a value is used.

--cases runs the same check over the oracle's makefiles in a scratch directory.
Each expected outcome distinguishes a variable or parse difference (finding)
from both makes rejecting the input (both-stop) and from a gate error.
"""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

from make381_db_diff import differences, parse_database
from make381_oracle import CASES, case_makefile


LABEL = 'make381-db-diff:'
ENV = {'PATH': '/usr/bin:/bin', 'LC_ALL': 'C', 'EIGS_TREE_LOCK_HELD': '1'}
GOAL = '__eigs_make381_db_probe__'


def executable(name):
    # Resolve before changing to the scratch tree or using the fixed PATH.
    found = shutil.which(name)
    if not found:
        raise ValueError(f'{name}: executable not found')
    return os.path.abspath(found)


def version(make):
    result = subprocess.run([make, '--version'], capture_output=True, env=ENV,
                            timeout=10, check=True)
    return result.stdout.partition(b'\n')[0].decode('utf-8', 'replace')


def database(make, root, filename, goal_file, definitions):
    result = subprocess.run(
        [make, '-p', '-n', '-q', '-f', filename, '-f', goal_file, GOAL, *definitions],
        cwd=root, env=ENV, capture_output=True, timeout=30)
    if result.returncode not in (0, 1, 2):
        raise ValueError(f'{make} exited with status {result.returncode}')
    return result


def diagnostic(result):
    return result.stderr.decode('utf-8', 'surrogateescape').strip().replace('`', "'")


def compare(makes, root, filename, goal_file, definitions):
    old, new = [database(make, root, filename, goal_file, definitions) for make in makes]
    if old.returncode == new.returncode == 2:
        return 'both-stop', [
            f'{LABEL} ERROR: both makes stop (exit 2, 2): '
            f'3.81: {diagnostic(old)} | current: {diagnostic(new)}']

    old_db, new_db = [parse_database(result.stdout.decode('utf-8', 'surrogateescape'))
                      for result in (old, new)]
    findings = differences(old_db, new_db)
    if 2 in (old.returncode, new.returncode):
        who, stopped = ('3.81', old) if old.returncode == 2 else ('current', new)
        findings.insert(0, f'only {who} make stops (exit 2): {diagnostic(stopped)}')

    outcome = 'finding' if findings else 'clean'
    status = 'FAIL' if findings else 'OK'
    summary = (f'{LABEL} {status}: {len(findings)} difference(s); '
               f'variables from a makefile: 3.81 {old_db.variable_count}, '
               f'current {new_db.variable_count} (entries read: {old_db.entries}, '
               f'{new_db.entries}); exit codes {old.returncode}, {new.returncode}')
    return outcome, [*(f'{LABEL} FAIL: {line}' for line in findings), summary]


def git(root, *args):
    result = subprocess.run(['git', '-C', root, *args], capture_output=True)
    if result.returncode:
        raise ValueError(os.fsdecode(result.stderr).strip())
    return os.fsdecode(result.stdout)


def check_tree(root, makes, versions, goal_file, definitions):
    root = Path(git(root, 'rev-parse', '--show-toplevel').rstrip('\n'))
    files = [name for name in git(root, 'ls-files', '-z').split('\0')
             if Path(name).name in ('GNUmakefile', 'Makefile', 'makefile') or name.endswith('.mk')]
    if not files:
        print(f'{LABEL} ERROR: {root} has no tracked makefile')
    read = 0
    found = False
    for name in files:
        print(f'{LABEL} reading {name}')
        try:
            outcome, report = compare(makes, root, name, goal_file, definitions)
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            print(f'{LABEL} ERROR: {name}: {exc}')
            continue
        print('\n'.join(report))
        read += outcome != 'both-stop'
        found |= outcome == 'finding'
    print(f'{LABEL} makefiles listed {len(files)}, read {read} ({versions})')
    if not files or read != len(files):
        return 2
    return int(found)


def check_cases(path, makes, current_version, tmp, goal_file):
    with open(path, encoding='utf-8') as handle:
        document = json.load(handle)
    cases = document.get('cases') if isinstance(document, dict) else None
    if not isinstance(cases, list) or not cases:
        raise ValueError(f'{path}: expected a nonempty list of cases')

    seen = set()
    mismatches = 0
    for case in cases:
        if not isinstance(case, dict):
            raise ValueError(f'{path}: expected a case object')
        name = case.get('name')
        if not isinstance(name, str) or not name or name in seen:
            raise ValueError(f'{path}: missing or duplicate case name {name!r}')
        seen.add(name)
        expected = case.get('expect')
        if expected not in ('clean', 'finding', 'both-stop'):
            raise ValueError(f'{name}: invalid or missing expect ({expected!r})')
        overrides = case.get('expect_by_version', {})
        if not isinstance(overrides, dict) or any(
                value not in ('clean', 'finding', 'both-stop') for value in overrides.values()):
            raise ValueError(f'{name}: invalid expect_by_version')
        expected = overrides.get(current_version, expected)
        if not isinstance(case.get('text'), str):
            raise ValueError(f'{name}: missing case text')
        (tmp / 'case.mk').write_bytes(case_makefile(case['text']).encode('utf-8'))
        try:
            outcome, report = compare(makes, tmp, 'case.mk', goal_file, [])
        except (OSError, ValueError, subprocess.SubprocessError) as exc:
            raise ValueError(f'{name}: {exc}') from exc
        if outcome != expected:
            mismatches += 1
            print(f'{LABEL} FAIL: {name}: expected {expected}, got {outcome}')
            print('\n'.join(report))
    status = 'FAIL' if mismatches else 'PASS'
    print(f'{LABEL} cases={len(cases)} mismatches={mismatches} {status}')
    return int(bool(mismatches))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', default='.', help='working tree to check')
    parser.add_argument('--make381', default=os.environ.get('MAKE381', '/usr/local/bin/make-3.81'))
    parser.add_argument('--make4', default='make')
    parser.add_argument('--define', action='append', default=[], metavar='NAME=VALUE',
                        help='set a make command-line variable in both tree runs')
    parser.add_argument('--selftest', '--cases', dest='cases', nargs='?', const=CASES, metavar='JSON',
                        help='compare each case with its recorded gate outcome')
    args = parser.parse_args()
    if any(not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*=.*', var) for var in args.define):
        parser.error('--define requires NAME=VALUE')
    if args.cases is not None and args.define:
        parser.error('--define applies only to tracked makefiles')

    try:
        old = executable(args.make381)
        old_version = version(old)
        if old_version != 'GNU Make 3.81':
            raise ValueError(f'{old} reports {old_version!r}')
    except (OSError, ValueError, subprocess.SubprocessError) as exc:
        print(f'{LABEL} SKIPPED: GNU Make 3.81 unavailable: {exc}')
        return 2 if os.environ.get('CI') == 'true' else 0

    current = executable(args.make4)
    current_version = version(current)
    major = re.fullmatch(r'GNU Make ([0-9]+)\..+', current_version)
    if not major or int(major.group(1)) < 4:
        raise ValueError(f'{current} reports {current_version!r}, expected current GNU Make')
    versions = f'{old_version} vs {current_version}'
    print(f'{LABEL} {versions}')
    with tempfile.TemporaryDirectory(prefix='make381-db-') as scratch:
        tmp = Path(scratch)
        goal_file = tmp / 'goal.mk'
        goal_file.write_text(f'{GOAL}: ; @:\n', encoding='ascii')
        makes = (old, current)
        if args.cases is not None:
            return check_cases(args.cases, makes, current_version, tmp, goal_file)
        return check_tree(args.root, makes, versions, goal_file, args.define)


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, KeyError, OSError, subprocess.SubprocessError) as error:
        print(f'{LABEL} ERROR: {error}', file=sys.stderr)
        sys.exit(2)
