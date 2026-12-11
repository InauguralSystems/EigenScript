"""Check the compile phase of ordinary file and -e runs, including nested compiles."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


def run_error(binary, directory, args):
    run = subprocess.run([binary, *args], cwd=directory, capture_output=True)
    if run.returncode != 1 or run.stdout:
        raise AssertionError((args, run.returncode, run.stdout, run.stderr))
    return run.stderr.decode("utf-8")


def check_case(binary, directory, args, fields, human):
    plain = run_error(binary, directory, args)
    if plain != human:
        raise AssertionError((args, plain, human))
    output = run_error(binary, directory, ["--json", *args])
    if output.count("\n") != 1 or not output.endswith("\n"):
        raise AssertionError((args, "expected one JSON line", output))
    diagnostic = json.loads(output)
    for key, expected in fields.items():
        if diagnostic[key] != expected:
            raise AssertionError((args, key, expected, diagnostic))
    print(f"  PASS: {fields['file']}: {fields['message']}")


def main(binary, directory):
    # These are the existing human diagnostics. A nested compile raises an
    # ordinary runtime error at its caller, whose frame and excerpt survive.
    message = "'break' outside a loop"
    prefix = f"Compile error line 1: {message}\n"
    human = prefix + "1 compile error(s) — aborting\n"
    (directory / "modbrk.eigs").write_text("break\n", encoding="utf-8")
    for args, filename in [(["modbrk.eigs"], "modbrk.eigs"), (["-e", "break"], "<eval>")]:
        fields = dict(version=1, code="E004", kind="compile", message=message,
                      file=filename, line=1, column=0, span=0, frames=[])
        check_case(binary, directory, args, fields, human)

    (directory / "multiple.eigs").write_text("\nbreak\ncontinue\n", encoding="utf-8")
    fields = dict(version=1, code="E004", kind="compile", message=message,
                  file="multiple.eigs", line=2, column=0, span=0, frames=[])
    human = (f"Compile error line 2: {message}\n"
             "Compile error line 3: 'continue' outside a loop\n"
             "2 compile error(s) — aborting\n")
    check_case(binary, directory, ["multiple.eigs"], fields, human)

    nested = [
        ('eval of "break"', "eval: compile error in code string", 6),
        ('load_file of "modbrk.eigs"', "load_file: compile error in 'modbrk.eigs'", 11),
        ("import modbrk", "import: compile errors in 'modbrk'", 1),
    ]
    for source, message, column in nested:
        filename = "main.eigs"
        (directory / filename).write_text(source + "\n", encoding="utf-8")
        frames = [dict(file=filename, line=1, function="<module>")]
        fields = dict(version=1, code="parse", kind="runtime", message=message,
                      file=filename, line=1, column=column, span=1, frames=frames)
        human = (f"{prefix}Error {filename}:1: {message}\n"
                 f"     1 | {source}\n       | {' ' * (column - 1)}^\n"
                 f"  at <module> ({filename}:1)\n")
        check_case(binary, directory, [filename], fields, human)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        main(Path(sys.argv[1]).resolve(), Path(tmp))
