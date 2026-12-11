#!/usr/bin/env python3
"""Keep the valgrind and bench jobs on the dev image, without package installs."""

import ast
import os
import shutil
import subprocess
from tempfile import NamedTemporaryFile
from pathlib import Path
import re
import sys

import yaml

from _shell_tokens import tokenize_file
from _python_execution import EXECUTION_CALL_NAMES, name_of
from enrolment_edges import executable_path, shell_commands


JOBS = ("valgrind", "bench")
IMAGE = "${{ needs.dev-image.outputs.image }}"


def load_yaml(path):
    return yaml.safe_load(path.read_text(encoding="utf-8"))


def python_commands(text):
    """Read literal shell snippets and argv lists passed to process launchers."""
    for node in ast.walk(ast.parse(text)):
        if not isinstance(node, ast.Call) or not node.args:
            continue
        if name_of(node.func) not in EXECUTION_CALL_NAMES - {"which"}:
            continue
        first = node.args[0]
        if isinstance(first, ast.Constant) and isinstance(first.value, str):
            yield from shell_commands(first.value)
        elif isinstance(first, (ast.Tuple, ast.List)):
            # Keep unknown argv positions; do not shift an operand into argv[0].
            yield [arg.value if isinstance(arg, ast.Constant) and isinstance(arg.value, str)
                   else "python3" if ast.unparse(arg) == "sys.executable" else ""
                   for arg in first.elts]


def make_plan(directory, goals):
    """Ask GNU Make which recipes the job would run, including generated/pattern rules.

    -B includes recipes even in a built checkout. -n still executes '+' and
    recursive-Make lines, so give recipes a no-op shell. Parse-time queries
    such as $(shell cat VERSION) retain the normal shell. A recursive make
    printed in the plan enters this same walker at its own working directory.
    """
    with NamedTemporaryFile(mode='w', suffix='.mk') as override:
        override.write(f"%: override SHELL := {shutil.which('true') or '/bin/true'}\n")
        override.flush()
        return subprocess.run(
            ['make', '--no-print-directory', '-Bn', '-f', 'Makefile', '-f', override.name, *goals],
            cwd=directory, env=dict(os.environ, MAKEFLAGS='', MFLAGS='', EIGS_TREE_LOCK_HELD='1'),
            stdin=subprocess.DEVNULL, capture_output=True, text=True, timeout=30)


def check(root, jobs, load_yaml):
    errors = []

    def script_path(word, source, cwd):
        # Shell scripts commonly derive ROOT or DIR from their location.
        word = re.sub(r'^\$\{?(?:GITHUB_WORKSPACE|ROOT)\}?/', '', word)
        word = re.sub(r'^\$\{?DIR\}?/', str(source.parent) + '/', word)
        if Path(word).suffix in ('.sh', '.py'):
            candidate = (root / cwd / word).resolve()
            if candidate.is_relative_to(root) and candidate.is_file():
                return candidate.relative_to(root)
        script = executable_path(word, source, root)
        if script:
            path = (root / script).resolve()
            if path.is_relative_to(root):
                return path.relative_to(root)
        return None

    def walk_steps(steps, source, parent, seen, directory):
        for index, step in enumerate(steps, 1):
            where = f"{parent} > step {index} {step.get('name', '')}".rstrip()
            # Each job step gets its own walk, so its findings carry that step's name.
            visited = set() if seen is None else seen
            if 'run' in step:
                shell = step['run']
                if source.name in ('action.yml', 'action.yaml'):
                    shell = re.sub(r'\$\{\{\s*github\.action_path\s*\}\}|\$\{GITHUB_ACTION_PATH\}|\$GITHUB_ACTION_PATH\b',
                                   source.parent.as_posix(), shell)
                shell = re.sub(r'\$\{\{.*?\}\}', 'EXPRESSION', shell, flags=re.S)
                directory_for_step = Path(step.get('working-directory', directory))
                tokenize_file(shell, where)
                walk_commands(shell_commands(shell), source, where, visited, directory_for_step)
            if 'uses' not in step:
                continue
            action = step['uses']
            if not action.startswith('./'):
                if action.partition('@')[0] != 'actions/checkout':
                    errors.append(f"{where}: unapproved action {action}")
                continue
            directory = (root / action).resolve()
            if not directory.is_relative_to(root):
                errors.append(f"{where}: local action outside checkout: {action}")
                continue
            manifest = next((directory / n for n in ('action.yml', 'action.yaml')
                             if (directory / n).is_file()), None)
            if manifest is None:
                errors.append(f"{where}: local action has no manifest: {action}")
                continue
            relative = manifest.relative_to(root)
            if relative in visited:
                continue
            visited.add(relative)
            runs = load_yaml(manifest).get('runs') or {}
            if runs.get('using') != 'composite':
                errors.append(f"{where}: cannot inspect non-composite action {action}")
            else:
                walk_steps(runs['steps'], relative, f"{where} > {relative}", visited, Path("."))

    def walk_commands(commands, source, where, seen, cwd):
        for words in commands:
            if not words:
                continue
            program = Path(words[0]).name
            if program == 'cd' and len(words) == 2:
                path = (root / cwd / words[1]).resolve()
                if path.is_relative_to(root) and path.is_dir():
                    cwd = path.relative_to(root)
                continue
            installs_deb = program == 'dpkg' and any(w in ('-i', '--install') for w in words[1:])
            if program in {'apt', 'apt-get'} or installs_deb:
                errors.append(f"{where}: package install command {program} in {source}")
                continue
            if program in ('make', 'gmake', '$(MAKE)', '${MAKE}'):
                # Keep the inspected goal and directory explicit. Unknown Make
                # flags must not be able to suppress output or replace our Makefile.
                directory = root / cwd
                goals = []
                args = iter(words[1:])
                for arg in args:
                    if arg == '-C' or arg.startswith('-C'):
                        directory /= arg[2:] or next(args, '')
                    elif arg == '--no-print-directory' or re.fullmatch(r'-j[0-9]*', arg):
                        continue
                    elif re.fullmatch(r'[\w./-]+', arg) and not arg.startswith('-'):
                        goals.append(arg)
                    else:
                        errors.append(f"{where}: cannot inspect make argument {arg!r}")
                        break
                else:
                    directory = directory.resolve()
                    key = ('make', directory, tuple(goals))
                    if key in seen:
                        continue
                    seen.add(key)
                    if not directory.is_relative_to(root) or not (directory / 'Makefile').is_file():
                        errors.append(f"{where}: cannot inspect Makefile in {directory}")
                        continue
                    plan = make_plan(directory, goals)
                    where_make = f"{where} > make {' '.join(goals)}".rstrip()
                    if plan.returncode:
                        errors.append(f"{where_make}: cannot resolve recipes: {plan.stderr.strip()}")
                        continue
                    relative = directory.relative_to(root)
                    walk_commands(shell_commands(plan.stdout), relative / 'Makefile',
                                  where_make, seen, relative)
                continue
            word = words[0]
            if program in ('bash', 'sh', 'dash', 'python', 'python3', '.', 'source'):
                args = iter(words[1:])
                for word in args:
                    if word == '-c':
                        code = next(args, '')
                        nested = python_commands(code) if program.startswith('python') else shell_commands(code)
                        walk_commands(nested, source, where, seen, cwd)
                        break
                    if not word.startswith('-'):
                        break
                else:
                    continue
            script = script_path(word, source, cwd)
            if script is None or (script, cwd) in seen:
                continue
            seen.add((script, cwd))
            text = (root / script).read_text(encoding="utf-8")
            if script.suffix == '.py':
                nested = python_commands(text)
            else:
                tokenize_file(text, str(script))
                nested = shell_commands(text)
            walk_commands(nested, script, where, seen, cwd)

    for name in JOBS:
        job = jobs.get(name) or {}
        container = job.get('container')
        parent = f"FAIL [dev-image-jobs] #2341 ci.yml:{name}"
        if not isinstance(container, dict) or container.get('image') != IMAGE:
            errors.append(f"{parent}: expected container.image {IMAGE}")
        directory = job.get('defaults', {}).get('run', {}).get('working-directory', '.')
        walk_steps(job.get('steps', []), Path('.github/workflows/ci.yml'), parent, None, Path(directory))
    return errors


if __name__ == "__main__":
    if sys.argv[1:] == ["--selftest"]:
        from dev_image_jobs_test import selftest
        selftest()
    else:
        root = Path(__file__).resolve().parents[1]
        failures = check(root, load_yaml(root / '.github/workflows/ci.yml')['jobs'], load_yaml)
        if failures:
            print('\n'.join(failures))
            sys.exit(1)
        print(f"dev-image-jobs: OK — checked {', '.join(JOBS)} (#2341)")
