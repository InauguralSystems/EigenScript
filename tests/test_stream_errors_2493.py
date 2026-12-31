"""Check stream failure, replacement and teardown under a real file-size limit."""
import errno
import os
from pathlib import Path
import resource
import signal
import struct
import subprocess
import sys
import tempfile
from textwrap import indent

BINARY = Path(sys.argv[1]).resolve()
TIERS = {"interpreter": {"EIGS_JIT_OFF": "1"}, "default": {},
         "osr": {"EIGS_JIT_OSR_THRESHOLD": "1"}}
LARGE = os.strerror(errno.EFBIG)
MISSING = os.strerror(errno.ENOENT)
FIRST = struct.pack("=4I4d", 1, 1, 4, 0, 0, 1, 2, 3)
SECOND = struct.pack("=4Id", 1, 1, 1, 0, 1)
WRITE_FOUR = '''print of (stream_open of ["a.bin", 4])
for i in range of 4:
    print of (stream_write of i)
'''
REPLACE = WRITE_FOUR + '''print of (stream_open of ["b.bin", 1])
print of (stream_write of 1)
print of (stream_close of null)
'''
# Exceed stdio's buffer during a write. The exception leaves the FILE open
# and failed, even when fclose later has nothing left to flush.
FAIL_WRITE = '''stream_open of ["a.bin", 65536]
try:
    for i in range of 65536:
        if not (stream_write of i):
            print of "returned false"
            break
catch e:
    print of (e.kind + "|" + e.message)
'''


def caught(call):
    return (f'try:\n    print of ({call})\ncatch e:\n'
            '    print of (e.kind + "|" + e.message)\n')


def limit_file():
    # Exercise the CLI with the default disposition, as in a shell (#3415).
    signal.signal(signal.SIGXFSZ, signal.SIG_DFL)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    resource.setrlimit(resource.RLIMIT_FSIZE, (24, 24))


def run(source, env, limited=True):
    with tempfile.TemporaryDirectory(prefix="stream-2493-") as directory:
        path = Path(directory)
        program = path / "case.eigs"
        program.write_text(source)
        result = subprocess.run([str(BINARY), str(program)], cwd=path, env=env,
                                text=True, capture_output=True, timeout=30,
                                preexec_fn=limit_file if limited else None)
        files = {p.name: p.read_bytes() for p in path.glob("*.bin")}
    return result, files


def check(name, source, env, stdout, code=0, diagnostic=None, files=None, limited=True):
    result, written = run(source, env, limited)
    # An io error may name the current operation or the original failed one.
    # Check its kind, file and system reason independently of that prefix.
    lines = ["io|" + s.split(": ", 1)[-1] if s.startswith("io|stream_") else s
             for s in result.stdout.splitlines()]
    errors = result.stderr.splitlines()
    stderr_ok = (not errors if diagnostic is None else
                 len(errors) == 1 and diagnostic in errors[0])
    if (result.returncode == code and lines == stdout and stderr_ok and
            (files is None or files == written)):
        print(f"PASS: {name}")
        return True
    print(f"FAIL: {name} (exit {result.returncode}, stdout={result.stdout!r}, "
          f"stderr={result.stderr!r}, files={list(written)})")
    return False


def rows(tier, env):
    full = f"io|'a.bin': {LARGE}"
    no_write = "value|stream_write: no stream is open"
    no_close = "value|stream_close: no stream is open"
    end_checks = caught("stream_write of 1") + caught("stream_close of null")
    succeed = ["true"] * 5
    cases = [
        ("text write past file limit",
         caught('write_text of ["a.bin", "' + "x" * 5000 + '"]'),
         [f"io|write_text: 'a.bin': {LARGE}"], {}),
        ("byte write past file limit",
         caught('write_bytes of ["a.bin", [65 for _i in range of 5000], 0]'),
         [f"io|write_bytes: 'a.bin': {LARGE}"], {}),
        ("captured child has default file limit signal",
         f'r is exec_capture of ["sh", "-c", "printf ready; kill -{int(signal.SIGXFSZ)} $$; printf survived"]\n'
         'print of r[0]\nprint of r[1]\n', ["-1", "ready"], {}),
        ("replacement succeeds byte-for-byte", REPLACE, succeed + ["true"] * 3,
         dict(files={"a.bin": FIRST, "b.bin": SECOND}, limited=False)),
        ("replacing a stream whose close fails", WRITE_FOUR +
         caught('stream_open of ["b.bin", 1]') + end_checks,
         succeed + [full, no_write, no_close], dict(files={"a.bin": FIRST[:24]})),
        ("failed open leaves no stream", WRITE_FOUR +
         caught('stream_open of ["absent/b.bin", 1]') + end_checks,
         succeed + [f"io|'absent/b.bin': {MISSING}", no_write, no_close],
         dict(files={"a.bin": FIRST}, limited=False)),
        ("failed explicit close releases stream", WRITE_FOUR + caught("stream_close of null") +
         end_checks, succeed + [full, no_write, no_close], dict(files={"a.bin": FIRST[:24]})),
    ]
    for action in ("stream_close of null", 'stream_open of ["b.bin", 1]'):
        cases.append(("failed write, write again, " + action,
                      FAIL_WRITE + caught("stream_write of 1") + caught(action) + end_checks,
                      [full, full, full, no_write, no_close],
                      dict(files={"a.bin": struct.pack("=4Id", 1, 1, 65536, 0, 0)})))
    for who, setup, stdout in (("main", WRITE_FOUR, succeed),
                               ("worker", "define writer(_) as:\n" + indent(WRITE_FOUR, "    ") +
                                'h is spawn of [writer, null]\nthread_join of h\n', succeed),
                               ("already failed", FAIL_WRITE, [full])):
        for exit_code in (None, 0, 7):
            ending = "" if exit_code is None else f"exit of {exit_code}\n"
            cases.append((f"{who} teardown, exit {exit_code}", setup + ending, stdout,
                          dict(code=1 if exit_code is None else exit_code, diagnostic=f"'a.bin': {LARGE}")))
    return [check(f"{tier}: {name}", source, env, stdout, **expected)
            for name, source, stdout, expected in cases]


if __name__ == "__main__":
    base = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
    planned = 18 * len(TIERS)
    print(f"PLAN: {planned}")
    results = []
    for tier, extra in TIERS.items():
        results.extend(rows(tier, {**base, **extra, "LC_ALL": "C"}))
    sys.exit(0 if len(results) == planned and all(results) else 1)
