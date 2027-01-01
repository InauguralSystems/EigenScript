"""#3285: distinguish errors from EOF and replay both ahead of a second input."""
from contextlib import contextmanager
import errno
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from io_failure_2487 import fail_io


BINARY = Path(sys.argv[1]).resolve()
ENV = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
ENV.update(LC_ALL="C", EIGS_REPLAY_STRICT="1")


@contextmanager
def input_fd(mode):
    if mode == "partial-line":
        # With the writer still open, the next read after "abc" fails.
        reader, writer = os.pipe()
        try:
            os.write(writer, b"abc")
            os.set_blocking(reader, False)
            yield reader
        finally:
            os.close(reader)
            os.close(writer)
    elif mode == "directory":
        fd = os.open(".", os.O_RDONLY)
        try:
            yield fd
        finally:
            os.close(fd)
    else:
        yield subprocess.DEVNULL


def check(fn, mode, expected, tier):
    with tempfile.TemporaryDirectory(prefix="read-3285-") as folder:
        root = Path(folder)
        data, other = root / "input", root / "other"
        data.write_bytes(b"abcdef")
        other.write_bytes(b"after")
        arg = "null" if fn == "read_line" else ('"."' if mode == "directory" else '"input"')
        expression = f"{fn} of {arg}"
        if fn.startswith("read_bytes"):
            expression = f"str_from_bytes of ({expression})"
        program = root / "case.eigs"
        program.write_text(f"""try:
    print of ({expression})
catch e:
    print of (e.kind + "|" + e.message)
print of (read_text of "other")
""")
        tape = root / "case.tape"
        fault = fail_io(data, mode) if mode in ("fread", "short") else {}
        args = [str(BINARY), "case.eigs"]
        with input_fd(mode) as fd:
            record = subprocess.run(args, cwd=root, stdin=fd, capture_output=True, timeout=20,
                                    env={**ENV, **fault, "EIGS_JIT_OFF": tier, "EIGS_TRACE": str(tape)})
        # Remove the fault, change both live inputs, and switch execution tiers.
        data.write_bytes(b"changed")
        other.unlink()
        replay = subprocess.run(args, cwd=root, input=b"changed\n", capture_output=True, timeout=20,
                                env={**ENV, "EIGS_JIT_OFF": str(1 - int(tier)), "EIGS_REPLAY": str(tape)})
        rows = [line for line in tape.read_bytes().splitlines() if line.startswith(b"N ")]
        ok = (len(rows) == 2 and rows[0].startswith(f"N 0 {fn}=".encode())
              and rows[1] == b'N 0 read_text="after"'
              and record.returncode == replay.returncode == 0 and not record.stderr and not replay.stderr
              and record.stdout == replay.stdout == (expected + "\nafter\n").encode())
        print("PASS:" if ok else "FAIL:", fn, mode, f"record JIT_OFF={tier}")
        if not ok:
            print("  record", record.returncode, record.stdout[:300], record.stderr[:300])
            print("  replay", replay.returncode, replay.stdout[:300], replay.stderr[:300])
            print("  records", rows[:2])
        return ok


def malformed_lines():
    with tempfile.TemporaryDirectory(prefix="line-3285-") as folder:
        root = Path(folder)
        (root / "case.eigs").write_text("print of (read_line of null)\n")
        args = [str(BINARY), "case.eigs"]
        tape = root / "case.tape"
        subprocess.run(args, cwd=root, input=b"", capture_output=True, timeout=20, check=True,
                       env={**ENV, "EIGS_TRACE": str(tape)})
        original = tape.read_bytes()
        prefix = b"N 0 read_line="
        if original.count(prefix + b"null\n") != 1:
            raise AssertionError("missing recorded EOF")
        for value in (b"[]", b"[1]", b'["x", "y"]'):
            tape.write_bytes(original.replace(prefix + b"null", prefix + value))
            replay = subprocess.run(args, cwd=root, input=b"live\n", capture_output=True,
                                    timeout=20, env={**ENV, "EIGS_REPLAY": str(tape)})
            ok = (replay.returncode == 3 and not replay.stdout
                  and b"refusing to replay" in replay.stderr)
            print("PASS:" if ok else "FAIL:", "invalid read_line", value)
            if not ok:
                print("  replay", replay.returncode, replay.stdout[:300], replay.stderr[:300])
            yield ok


def main():
    cases = []
    for fn in ("read_text", "read_bytes", "read_bytes_buf"):
        cases.append((fn, "short", "abc"))
        cases.append((fn, "fread", f"io|{fn}: 'input': {os.strerror(errno.EIO)}"))
    cases.extend([
        ("md5_file", "fread", f"io|md5_file: 'input': {os.strerror(errno.EIO)}"),
        ("md5_file", "directory", f"io|md5_file: '.': {os.strerror(errno.EISDIR)}"),
        ("read_line", "directory", f"io|read_line: 'stdin': {os.strerror(errno.EISDIR)}"),
        ("read_line", "partial-line", f"io|read_line: 'stdin': {os.strerror(errno.EAGAIN)}"),
        ("read_line", "eof", "null"),
    ])
    planned = 25
    print(f"PLAN: {planned}")
    results = [check(*case, tier) for case in cases for tier in ("0", "1")]
    results.extend(malformed_lines())
    return 0 if len(results) == planned and all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
