"""#2487: record to a limited file, then load complete and cut file tapes."""
import errno
import os
from pathlib import Path
import re
import resource
import signal
import subprocess
import sys
import tempfile

from io_failure_2487 import fail_io

# Cross the writer's 32 KiB staging threshold more than once. The first
# failed write must be the last, even if the next write would succeed.
SOURCE = """i is 0
loop while i < 4000:
    i is i + 1
print of i
"""
LIMIT = 4096
ENV = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
ENV["LC_ALL"] = "C"


def comparable(data):
    """Mask only the per-process key, preserving every byte offset."""
    return re.sub(rb"^(V [0-9]+ [^ \n]+ )[0-9a-f]{32}\n", rb"\g<1>00000000000000000000000000000000\n", data)


def limit_file():
    signal.signal(signal.SIGXFSZ, signal.SIG_DFL)
    resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
    resource.setrlimit(resource.RLIMIT_FSIZE, (LIMIT, LIMIT))


def record(exe, directory, limited=False, call=None, exit_code=None, missing=False):
    script = directory / "case.eigs"
    script.write_text(SOURCE + ("" if exit_code is None else f"exit of {exit_code}\n"))
    tape = directory / ("missing/trace" if missing else "trace")
    env = dict(ENV, EIGS_TRACE=str(tape))
    if call:
        env.update(fail_io(tape, call))
    # The CLI must finish the program and flush redirected stdout, even
    # when recording fails and the program requested its own exit code.
    output = directory / "stdout"
    with output.open("wb") as out:
        run = subprocess.run([exe, str(script)], env=env, stdout=out, stderr=subprocess.PIPE,
                             preexec_fn=limit_file if limited else None, timeout=30)
    return run.returncode, output.read_bytes(), run.stderr, tape.read_bytes() if tape.exists() else b""


def cut_tapes(full, limited):
    """Use the same damaged files for replay, the stepper and DAP."""
    body = full[:-2] if full.endswith(b"E\n") else full
    boundary = body[:body.rindex(b"L 0 4\n")]
    return [
        ("lost final line", boundary, 1),
        ("inside record", boundary + b"L 0 ", 1),
        ("missing end only", body, 1),
        ("torn end", body + b"E", 1),
        ("size limit", limited, 1),
        ("first session cut", boundary + full, 1),
        ("second session cut", full + boundary, 2),
        ("record after end", full + b"L 0 5\n", 1),
    ]


def main(exe, directory):
    results = []

    def check(label, ok, detail):
        results.append(ok)
        if ok:
            print(f"PASS: {label}")
        else:
            print(f"FAIL: {label} ({detail})")

    print("PLAN: 34")
    rc, out, err, full = record(exe, directory)
    check("completed session has one end record", rc == 0 and out == b"4000\n" and not err
          and full.endswith(b"L 0 4\nE\n") and full.splitlines().count(b"E") == 1,
          (rc, out, err, full[-50:]))
    path = directory / "trace"

    def diagnostic(reason, size):
        return f"trace: EIGS_TRACE={path}: {os.strerror(reason)} at byte {size}\n".encode()

    rc, out, err, data = record(exe, directory, missing=True)
    missing = directory / "missing/trace"
    check("open failure refuses before the program runs", rc == 3 and not out and not data and
          err == f"trace: cannot open EIGS_TRACE={missing}: {os.strerror(errno.ENOENT)}\n".encode(),
          (rc, out, err))

    for call in ("fwrite", "fflush", "fclose", None):
        rc, out, err, data = record(exe, directory, limited=not call, call=call)
        # The one-shot interposer lets any subsequent write succeed.
        # A valid prefix proves there was no hole, and no end after failure.
        if call == "fwrite":
            size_ok = 0 < len(data) < len(full) - 2
        elif call == "fflush":
            size_ok = len(data) == len(full) - 2
        elif call == "fclose":
            size_ok = len(data) == len(full)
        else:
            size_ok = len(data) == LIMIT
            limited = data
        expected = diagnostic(errno.EIO if call else errno.EFBIG, len(data))
        check(f"{call or 'size limit'} failure preserves output and reports the exact offset",
              rc == 3 and out == b"4000\n" and err == expected and size_ok and comparable(full).startswith(comparable(data)),
              (rc, out, err, len(data), data[-25:]))

    rc, out, err, data = record(exe, directory, limited=True, exit_code=7)
    check("trace failure takes precedence over exit of 7", rc == 3 and out == b"4000\n" and
          err == diagnostic(errno.EFBIG, LIMIT) and comparable(data) == comparable(limited), (rc, out, err))
    script = directory / "case.eigs"
    script.write_text(SOURCE)

    for reader in ("replay", "strict", "step"):
        args = [exe, str(script)]
        env = dict(ENV, EIGS_REPLAY=str(path))
        if reader == "strict":
            env["EIGS_REPLAY_STRICT"] = "1"
        if reader == "step":
            args, env = [exe, "--step", str(path)], ENV
        for name, content, session in [("two complete sessions", full + full, 0),
                                      *cut_tapes(full, limited)]:
            path.write_bytes(content)
            p = subprocess.run(args, input=b"", env=env, capture_output=True, timeout=15)
            if session:
                message = f"cut tape session {session}:".encode()
                ok = (p.returncode == 3 and not p.stdout and len(p.stderr.splitlines()) == 1
                      and message in p.stderr)
            elif reader == "strict":
                # The CLI has no second run to consume the next session.
                ok = p.returncode == 3 and b"unread B 0 " in p.stderr
            else:
                output_ok = b"step 1/" in p.stdout if reader == "step" else p.stdout == b"4000\n"
                ok = p.returncode == 0 and not p.stderr and output_ok
            check(f"{reader}: {name}", ok, (p.returncode, p.stdout[:120], p.stderr))
    return 0 if len(results) == 34 and all(results) else 1


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="trace-2487-") as tmp:
        sys.exit(main(str(Path(sys.argv[1]).resolve()), Path(tmp)))
