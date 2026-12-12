"""A failed mutation must preserve every acknowledged key, even across reopen."""
import errno
import os
from pathlib import Path
import resource
import signal
import subprocess
import sys
import tempfile

from io_failure_2487 import fail_io

BINARY = Path(sys.argv[1]).resolve()
BASE = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
BASE["LC_ALL"] = "C"
TIERS = {"interpreter": {"EIGS_JIT_OFF": "1"}, "default": {},
         "osr": {"EIGS_JIT_OSR_THRESHOLD": "1"}}
REASON = os.strerror(errno.EFBIG)
ERROR = f"io|'w.store': {REASON}"
INJECTED = f"'w.store': {os.strerror(errno.EIO)}"
OPEN = 'db is store_open of "w.store"\n'
PAD = 'pad is "' + "x" * 220 + '"\n'
# Exactly 16 records fit in the first data page (after header and catalog).
PAGE = 64 + 2 * 4096
FILL = OPEN + PAD + '''for i in range of 16:
    print of (store_put of [db, "rows", {"i": i, "s": pad}])
'''
KEYS = [str(i) for i in range(1, 17)]
READ = OPEN + PAD + '''print of (store_count of [db, "rows"])
for i in range of 16:
    row is store_get of [db, "rows", i + 1]
    print of (row.i == i and row.s == pad)
store_close of db
'''


def caught(call):
    return (f'try:\n    print of ({call})\ncatch e:\n'
            '    print of (e.kind + "|" + e.message)\n')


PUT = caught('store_put of [db, "rows", {"i": 16, "s": pad}]')
UPDATE = caught('store_update of [db, "rows", 1, {"i": 99, "s": pad}]')
DELETE = caught('store_delete of [db, "rows", 1]')
DROP = caught('store_drop of [db, "rows"]')
CLOSE = caught("store_close of db")
CLOSED = "value|store_close: store handle 1 has already been closed"


def run(path, env, argv, limit=None):
    def restrict():
        signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
        resource.setrlimit(resource.RLIMIT_FSIZE, (limit, limit))

    # Pipes keep the file-size limit from truncating the evidence.
    return subprocess.run(argv, cwd=path, env=env, text=True, capture_output=True,
                          timeout=30, preexec_fn=restrict if limit is not None else None)


def check(path, env, source, stdout, limit=None, code=0, drain=None):
    (path / "case.eigs").write_text(source)
    result = run(path, env, [BINARY, "case.eigs"], limit)
    # A later call may attribute the error to the original operation.
    lines = ["io|" + s.split(": ", 1)[-1] if s.startswith("io|store_") else s
             for s in result.stdout.splitlines()]
    diagnostics = result.stderr.splitlines()
    error_ok = (len(diagnostics) == 1 and drain in diagnostics[0]
                if drain else not diagnostics)
    if result.returncode == code and lines == stdout and error_ok:
        return True
    print(f"    expected exit {code}, stdout={stdout}, drain={drain}; "
          f"got exit {result.returncode}, stdout={result.stdout!r}, stderr={result.stderr!r}")
    return False


def store_rows(env):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        file = path / "w.store"
        yield "initial header", check(path, env, caught('store_open of "w.store"'), [ERROR], 16)
        if file.exists():
            file.unlink()
        control = check(path, env, FILL + CLOSE, KEYS + ["null"])
        original = file.read_bytes()
        yield "control", control and len(original) == PAGE

        # Cover both a page-aligned failure and a partially written extension.
        # A failed update must also undo its tombstone. For delete and drop,
        # the limit falls *inside* the existing page, past the first key.
        for name, limit, first in (("extension", PAGE, PUT),
                                   ("partial extension", 10000, PUT),
                                   ("replacement", PAGE, UPDATE),
                                   ("delete", 4200, DELETE),
                                   ("drop", 4200, DROP)):
            if first == PUT:
                file.unlink()
                setup, prefix = FILL, KEYS
            else:
                file.write_bytes(original)
                setup, prefix = OPEN + PAD, []
            source = setup + first + PUT + UPDATE + DELETE + DROP + CLOSE + CLOSE
            yield name + " and failed handle", check(
                path, env, source, prefix + [ERROR] * 6 + [CLOSED], limit)
            intact = file.read_bytes() == original
            reopened = check(path, env, READ, ["16"] + ["true"] * 16)
            yield name + " preserves bytes and all 16 keys on reopen", intact and reopened

        for status in (None, 0, 7):
            file.write_bytes(original)
            ending = "" if status is None else f"exit of {status}\n"
            yield f"failed store at shutdown, exit {status}", check(
                path, env, OPEN + PAD + PUT + ending, [ERROR], PAGE,
                code=1 if status is None else status, drain=f"'w.store': {REASON}")

        # A tiny 17th row fits without extending the store. Drop just one
        # write or flush, then let all later I/O succeed. In particular,
        # catalog and header failures must undo an already-written record.
        insert = caught('store_put of [db, "rows", {}]')
        for call, nth in (("fwrite", 1), ("fflush", 1), ("fflush", 2), ("fflush", 3)):
            file.write_bytes(original)
            failing = {**env, **fail_io(file, call, nth)}
            reported = check(path, failing, OPEN + insert + DELETE + CLOSE,
                             ["io|" + INJECTED] * 3)
            yield f"one failed {call} #{nth} rolls back", reported and file.read_bytes() == original

        # A second handle grows the file after the first opens it. If the
        # stale handle writes at all, force a short write after the second
        # handle's three successful writes (data, catalog, header). Rolling
        # back to the original size would erase its acknowledged record.
        file.unlink()
        seeded = check(path, env, OPEN + CLOSE, ["null"])
        stale = OPEN + '''other is store_open of "w.store"
print of (store_put of [other, "saved", {"s": "kept"}])
store_close of other
''' + insert + CLOSE
        failing = {**env, **fail_io(file, "fwrite", 4)}
        refused = check(path, failing, stale, ["1", "io|" + INJECTED, "io|" + INJECTED])
        read = OPEN + '''row is store_get of [db, "saved", 1]
print of row.s
store_close of db
'''
        reopened = check(path, env, read, ["kept"])
        yield "stale handle preserves the other writer's key", seeded and refused and reopened

        # A genuine close failure, independent of the failed-handle path.
        # The interposer actually closes the file before returning EOF.
        bad_close = {**env, **fail_io(file, "fclose")}
        file.write_bytes(original)
        yield "close error releases handle", check(
            path, bad_close, OPEN + CLOSE + CLOSE, ["io|" + INJECTED, CLOSED])
        file.write_bytes(original)
        yield "close error at shutdown", check(
            path, bad_close, 'store_open of "w.store"\n', [], code=1, drain=INJECTED)


def bundle_row():
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)
        (path / "app.eigs").write_text('print of "executed"\n')
        build = run(path, BASE, [BINARY, "--bundle", "app.eigs", "app"])
        if build.returncode:
            print(build)
            return False
        if build.stderr:
            print(build.stderr, end="")
        # The first entry fits in stdio's buffer. Its flush fails on fclose,
        # before extraction can reach any larger files or run the entry point.
        result = run(path, BASE, [path / "app"], 1)
        if (result.returncode == 3 and not result.stdout and
                len(result.stderr.splitlines()) == 1 and "app.eigs" in result.stderr
                and REASON in result.stderr):
            return True
        print(result)
        return False


if __name__ == "__main__":
    print("PLAN: 67")  # 22 rows per tier, plus extraction before VM startup.
    results = []
    for tier, extra in TIERS.items():
        for name, ok in store_rows({**BASE, **extra}):
            print(f"{'PASS' if ok else 'FAIL'}: {tier} {name}")
            results.append(ok)
    ok = bundle_row()
    print(f"{'PASS' if ok else 'FAIL'}: failed close of bundled script")
    sys.exit(0 if len(results) == 66 and all(results) and ok else 1)
