"""Exercise the documented zero-argument builtins, including optional builds."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from sanitizer_diagnostic import hard_diagnostic

ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(sys.argv[1]).resolve()


def require(condition, detail):
    if not condition:
        raise SystemExit(f"no-argument contract failed: {detail}")


def inventory():
    docs = (ROOT / "docs/reference/BUILTINS.md").read_text()
    # An overload may appear in the same signature cell or on another row.
    signatures = {}
    for name, forms in re.findall(r"^\| `(\w+)` \| (.*?) \|", docs, re.M):
        signatures.setdefault(name, set()).add(forms)
    documented = {name for name, forms in signatures.items()
                  if forms == {f"`{name} of null`"}}
    src = (ROOT / "src/builtins.c").read_text()
    table = src.split("eigs_no_arg_builtins[] = {", 1)[1].split("};", 1)[0]
    names = re.findall(r'"(\w+)"', table)
    require(names and sorted(names) == sorted(documented),
            ("table vs signatures", set(names) ^ documented))
    guarded = []
    sites = []
    for path in (ROOT / "src").glob("*.c"):
        text = path.read_text()
        sites.extend(re.findall(r'\bREQUIRE_NO_ARG\s*\(\s*\w+\s*,\s*"(\w+)"', text))
        guarded.extend(re.findall(
            r'Value\s*\*\s*builtin_(\w+)\(Value \*arg\)\s*\{\s*'
            r'REQUIRE_NO_ARG\(arg, "\1"\);', text))
    require(sorted(sites) == sorted(names), ("guard vs table", set(sites) ^ documented))
    require(sorted(guarded) == sorted(sites), ("misplaced guard", set(sites) ^ set(guarded)))
    return names


def run(src, mode=None, lint=False, tape=None, stdin=""):
    with tempfile.TemporaryDirectory() as d:
        path = Path(d) / "test.eigs"
        path.write_text(src)
        env = os.environ.copy()
        for key in ("EIGS_STRICT", "EIGS_TRACE", "EIGS_REPLAY", "DATABASE_URL"):
            env.pop(key, None)
        if mode is not None:
            env["EIGS_STRICT"] = mode
        if tape:
            env["EIGS_TRACE"] = str(tape)
        cmd = [BINARY, *(["--lint", "--json"] if lint else []), path]
        r = subprocess.run(cmd, cwd=d, env=env, input=stdin, capture_output=True,
                           text=True, timeout=30)
        output = r.stdout + "\n" + r.stderr
        require(not hard_diagnostic(output), output)
        require(r.returncode == 0 or (lint and r.returncode == 1), output)
        # Keep leak-only reports visible to the section's rc_ok tally.
        if r.stderr:
            sys.stderr.write(r.stderr)
        return r.stdout


def check_lint(names):
    cases = [(name, '"x"') for name in names]
    cases += [("http_request_headers", '"origin"'), ("http_session_id", "5"),
              ("monotonic_ms", '{"k": 1}'), ("args", "5"), ("shared_keys", "7"),
              ("pi", "true"), ("pi", "[2,3]"), ("pi", "([2])"), ("pi", "-2")]
    source = "".join(f"{name} of {arg}\n" for name, arg in cases)
    source += """pi of null
pi of []
pi of [null]
x is 2
pi of x
"""
    rows = json.loads(run(source, lint=True))
    got = [r["line"] for r in rows if r["code"] == "W025"]
    require(sorted(got) == list(range(1, len(cases) + 1)), ("W025", got))
    source = """define f(random) as:
    return random of 3
define flush(x) as:
    return x
flush of 4
"""
    rows = json.loads(run(source, lint=True))
    got = [r["line"] for r in rows if r["code"] == "W025"]
    require(not got, ("shadowed W025", got))


def probe(name, arg):
    call = f"{name} of {arg}"
    if name == "mktemp":
        # mktemp creates its file outside the probe's temporary directory.
        call = f"remove_file of ({call})"
    return f"""try:
    {call}
    print of "ok"
catch e:
    print of (e.kind + " " + e.message)
"""


def check_runtime(names, mode):
    # A valid no-arg call may still report a state error (e.g. no stream).
    # Probe stubs through the same program in every profile.
    args = {'http_request_headers': ('"origin"', "str"), 'http_session_id': ("5", "num"),
            'args': ("5", "num"), 'shared_keys': ("7", "num"),
            'monotonic_ms': ('{"k": 1}', "dict")}
    src = "".join(probe(n, a) for n in names
                  for a in (args.get(n, ('"x"', "str"))[0], "null", "[]"))
    rows = run(src, mode).splitlines()
    require(len(rows) == 3 * len(names), rows)
    present = []
    for i, name in enumerate(names):
        bad, null, empty = rows[i*3:i*3+3]
        if "capability unavailable" in null:
            require(bad == null == empty, (name, bad, null, empty))
            continue
        present.append(name)
        kind = args.get(name, (None, "str"))[1]
        require(bad == f"type_mismatch {name}: takes no argument (got {kind})", (name, mode, bad))
        expected = "ok"
        if name == "task_recv":
            expected = "deadlock task_recv: no possible sender"
        elif name == "stream_close":
            expected = "value stream_close: no stream is open"
        elif name in ("http_request_body", "http_session_id", "http_request_headers"):
            expected = f"value {name}: no request is being answered"
        require(null == empty == expected, (name, mode, null, empty))
    require("clock_unix" in present, present)
    src = probe("clock_unix", "true") + probe("pi", "[1, 2]")
    require(run(src, mode).splitlines() == [
        "type_mismatch clock_unix: does not take a bool argument",
        "type_mismatch pi: takes no argument (got list)",
    ], "bool gate or nonempty list")
    if "shared_clear" in present:
        src = 'shared_set of ["keep", 42]\n' + probe("shared_clear", '"keep"')
        src += 'print of (shared_get of "keep")\n'
        require(run(src, mode).splitlines() ==
                ["type_mismatch shared_clear: takes no argument (got str)", "42"], "store mutated")
    with tempfile.TemporaryDirectory() as d:
        tape = Path(d) / "trace"
        src = 'f is random\n' + probe("f", "3") + probe("random", "null")
        src += probe("read_line", "3") + "print of (read_line of [])\n"
        require(run(src, mode, tape=tape, stdin="first").splitlines() == [
            "type_mismatch random: takes no argument (got num)", "ok",
            "type_mismatch read_line: takes no argument (got num)", "first",
        ], "alias or input consumed")
        records = re.findall(rb"^N \d+ (\w+)=", tape.read_bytes(), re.M)
        require(records == [b"random", b"read_line"], ("unexpected records", records))
    return len(present)


names = inventory()
check_lint(names)
counts = [check_runtime(names, mode) for mode in (None, "0", "1")]
require(len(set(counts)) == 1, counts)
print(f"PASS: no-arg signatures={len(names)} exercised={counts[0]} modes=3")
