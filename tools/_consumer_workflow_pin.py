"""Read the first literal EigenScript clone pin from a consumer's CI workflows."""

from pathlib import Path
import re
import sys

import yaml

from _shell_tokens import ShellLexError, simple_commands, tokenize, unquote


REPOSITORY = "https://github.com/InauguralSystems/EigenScript"
LITERAL_REF = re.compile(r"[A-Za-z0-9_][A-Za-z0-9._/+\-]*")
PREFERRED = ("ci.yml", "tests.yml", "test.yml")
CLONE_FLAGS = {"--single-branch", "--no-single-branch", "--quiet", "-q", "--verbose",
               "-v", "--no-checkout", "-n", "--no-tags", "--recurse-submodules"}
CLONE_OPTIONS = {"--branch", "-b", "--depth", "--filter", "--config", "-c",
                 "--origin", "-o", "--reference", "--reference-if-able"}


def clone_pin(command):
    if command[0].role != "command":
        return None
    words = [unquote(token.text) for token in command]
    if words[:2] != ["git", "clone"]:
        return None

    # Only consume recognised options so a destination or an option operand
    # can never be mistaken for the repository being cloned.
    i = 2
    pin = None
    while i < len(words):
        if words[i] == "--":
            i += 1
            break
        if words[i] in CLONE_FLAGS:
            i += 1
            continue
        option, equals, value = words[i].partition("=")
        if option not in CLONE_OPTIONS:
            break
        i += 1
        if not equals:
            if i == len(words):
                return None
            value = words[i]
            i += 1
        if option in ("--branch", "-b"):
            pin = value
    if len(words[i:]) not in (1, 2) or words[i] not in (REPOSITORY, REPOSITORY + ".git"):
        return None
    return pin if pin and LITERAL_REF.fullmatch(pin) else None


def run_scripts(path):
    try:
        data = yaml.load(path.read_text(encoding="utf-8"), Loader=yaml.BaseLoader)
    except (OSError, ValueError, yaml.YAMLError) as error:
        print(f"{path}: cannot read workflow: {error}", file=sys.stderr)
        return
    jobs = data.get("jobs") if isinstance(data, dict) else None
    if isinstance(jobs, dict):
        for job in jobs.values():
            steps = job.get("steps") if isinstance(job, dict) else None
            if isinstance(steps, list):
                for step in steps:
                    if isinstance(step, dict) and isinstance(step.get("run"), str):
                        yield step["run"]


def workflow_pin(directory):
    # Prefer the same named workflows as accept_cmd_of, then filename order.
    preferred = [directory / name for name in PREFERRED]
    others = sorted(path for path in directory.iterdir()
                    if path.name not in PREFERRED and path.suffix in (".yaml", ".yml"))
    for path in preferred + others:
        if not path.is_file():
            continue
        for script in run_scripts(path):
            if "git" not in script or "clone" not in script:
                continue
            try:
                commands = simple_commands(tokenize(script))
            except ShellLexError as error:
                print(f"{path}: cannot read clone command: {error}", file=sys.stderr)
                continue
            for command in commands:
                pin = clone_pin(command)
                if pin:
                    return pin
    return ""


if __name__ == "__main__":
    print(workflow_pin(Path(sys.argv[1])))
