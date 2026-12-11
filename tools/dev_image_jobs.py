#!/usr/bin/env python3
"""Keep the valgrind and bench jobs on the dev image, without package installs."""

import ast
from collections import defaultdict
from pathlib import Path
import re
import sys

import yaml

from _shell_tokens import tokenize_file
from _python_execution import EXECUTION_CALL_NAMES, name_of
from enrolment_edges import executable_path, make_rules, shell_commands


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


def check(root, jobs, load_yaml):
    rules = defaultdict(list)
    for target, deps, command in make_rules(root / "Makefile"):
        rules[target].append((deps, command))
    errors = []

    def script_path(word, source):
        # Shell scripts commonly derive ROOT or DIR from their location.
        word = re.sub(r'^\$\{?(?:GITHUB_WORKSPACE|ROOT)\}?/', '', word)
        word = re.sub(r'^\$\{?DIR\}?/', str(source.parent) + '/', word)
        script = executable_path(word, source, root)
        if script:
            path = (root / script).resolve()
            if path.is_relative_to(root):
                return path.relative_to(root)
        return None

    def walk_steps(steps, source, parent, seen):
        for index, step in enumerate(steps, 1):
            where = f"{parent} > step {index} {step.get('name', '')}".rstrip()
            # Each job step gets its own walk, so its findings carry that step's name.
            visited = set() if seen is None else seen
            if 'run' in step:
                shell = re.sub(r'\$\{\{.*?\}\}', 'EXPRESSION', step['run'], flags=re.S)
                tokenize_file(shell, where)
                walk_commands(shell_commands(shell), source, where, visited)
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
                walk_steps(runs['steps'], relative, f"{where} > {relative}", visited)

    def walk_commands(commands, source, where, seen):
        for words in commands:
            if not words:
                continue
            program = Path(words[0]).name
            installs_deb = program == 'dpkg' and any(w in ('-i', '--install') for w in words[1:])
            if program in {'apt', 'apt-get'} or installs_deb:
                errors.append(f"{where}: package install command {program} in {source}")
                continue
            if program in ('make', 'gmake', '$(MAKE)', '${MAKE}'):
                pending = [target for target in words[1:] if target in rules]
                while pending:
                    target = pending.pop()
                    if ('make', target) in seen:
                        continue
                    seen.add(('make', target))
                    for dependencies, recipe in rules[target]:
                        pending.extend(dep for dep in dependencies if dep in rules)
                        if recipe:
                            walk_commands(shell_commands(recipe.lstrip('@+-')), Path('Makefile'),
                                          f"{where} > make {target}", seen)
                continue
            word = words[0]
            if program in ('bash', 'sh', 'dash', 'python', 'python3', '.', 'source'):
                args = iter(words[1:])
                for word in args:
                    if word == '-c':
                        code = next(args, '')
                        nested = python_commands(code) if program.startswith('python') else shell_commands(code)
                        walk_commands(nested, source, where, seen)
                        break
                    if not word.startswith('-'):
                        break
                else:
                    continue
            script = script_path(word, source)
            if script is None or script in seen:
                continue
            seen.add(script)
            text = (root / script).read_text(encoding="utf-8")
            if script.suffix == '.py':
                nested = python_commands(text)
            else:
                tokenize_file(text, str(script))
                nested = shell_commands(text)
            walk_commands(nested, script, where, seen)

    for name in JOBS:
        job = jobs.get(name) or {}
        container = job.get('container')
        parent = f"FAIL [dev-image-jobs] #2341 ci.yml:{name}"
        if not isinstance(container, dict) or container.get('image') != IMAGE:
            errors.append(f"{parent}: expected container.image {IMAGE}")
        walk_steps(job.get('steps', []), Path('.github/workflows/ci.yml'), parent, None)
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
