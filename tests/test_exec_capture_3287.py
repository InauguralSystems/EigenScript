"""Black-box output, child lifetime and --test checks for #3287."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


BINARY = Path(sys.argv[1]).resolve()
ENV = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
ENV["LC_ALL"] = "C"
LIMIT = 10 * 1024 * 1024
HARD = 512 * 1024 * 1024


def run(folder, *args, **env):
    return subprocess.run([BINARY, *args], cwd=folder, capture_output=True, text=True,
                          env={**ENV, **env}, timeout=30)


def error(limit):
    return (f"io|exec_capture: stdout exceeds the {limit}-byte cap, "
            f"pass [[command, ...], seconds, max_bytes] up to {HARD} bytes")


def probe(folder, args, expected, tail="", **env):
    src = folder / "call.eigs"
    fields = "r[0], len of r[1]"
    if expected.startswith("text:"):
        fields += ", r[1]"
    src.write_text(f"""try:
    r is exec_capture of {json.dumps(args)}
    print of [{fields}]
catch e:
    print of (e.kind + "|" + e.message)
{tail}""")
    result = run(folder, src, **env)
    want = expected.removeprefix("text:")
    if result.returncode or result.stderr or result.stdout != want + "\n":
        raise ValueError(f"rc={result.returncode}, got {result.stdout[:200]!r}, "
                         f"stderr={result.stderr[:200]!r}, want {want!r}")


def reaped(folder, seconds):
    # Check while the calling VM is still alive. An unreaped zombie still
    # answers kill(pid, 0). A writer that isn't killed will sleep past
    # the deadline (or return a visible marker on the untimed path).
    child = ("import os,time; open('pid','w').write(str(os.getpid())); "
             "os.write(1,b'12345678'); time.sleep(4); open('survived','w').close()")
    check = """import os
pid = int(open('pid').read())
try:
    os.kill(pid, 0)
except ProcessLookupError:
    print('reaped' if not os.path.exists('survived') else 'late')
else:
    print('alive')
"""
    cmd = [sys.executable, "-c", check]
    tail = f'print of (trim of (exec_capture of {json.dumps(cmd)})[1])\n'
    probe(folder, [[sys.executable, "-c", child], seconds, 7], error(7) + "\nreaped", tail)


def rejected(folder, options, kind):
    src = folder / "bad.eigs"
    args = [["sh", "-c", "touch started"], *options]
    src.write_text(f"""try:
    print of (exec_capture of {json.dumps(args)})
catch e:
    print of e.kind
""")
    r = run(folder, src)
    if (r.returncode or r.stderr or r.stdout != kind + "\n" or (folder / "started").exists()):
        raise ValueError(f"rc={r.returncode}, out={r.stdout[:120]!r}, err={r.stderr[:120]!r}")


def runner(folder, options):
    big = folder / "test_big.eigs"
    after = folder / "test_after.eigs"
    tapes = folder / "tapes"
    tapes.mkdir()
    big.write_text("""s is "a"
for i in range of 20:
    s is s + s
for j in range of 11:
    write of s
""")
    after.write_text('write_text of ["ran", "yes"]\n')
    r = run(folder, "--test", *options, big, after, TMPDIR=str(tapes))
    reason = error(LIMIT).split("|")[1]
    ok = (r.returncode == 1 and not r.stderr and (folder / "ran").read_text() == "yes"
          and not list(tapes.iterdir()))
    if "--json" in options:
        report = json.loads(r.stdout)
        a, b = report["results"]
        ok = (ok and (report["files"], report["passed"], report["failed"]) == (2, 1, 1)
              and a["status"] == "fail" and a["exit_code"] == -1
              and a.get("capture_error") == reason and not a.get("tape")
              and b["status"] == "pass" and "capture_error" not in b)
    else:
        ok = (ok and "FAIL  " + str(big) in r.stdout and reason in r.stdout
              and "PASS  " + str(after) in r.stdout and "replay:" not in r.stdout)
    if not ok:
        raise ValueError(f"rc={r.returncode}, out={r.stdout[:280]!r}, err={r.stderr[:140]!r}")


def descriptors(folder, redirect):
    # Check captured bytes independently of the host's own stdout. Give
    # the host a nonempty stdin so an inherited input stream fails too.
    (folder / "fd.eigs").write_text("""sent is exec_capture of ["sh", "-c", "printf abc; exit 0"]
got is exec_capture of ["cat", "-"]
write_text of ["result", str of [sent, got]]
""")
    r = subprocess.run(
        ["sh", "-c", f'exec "$1" fd.eigs {redirect}', "sh", BINARY],
        env=ENV, cwd=folder, capture_output=True, text=True, input="host input", timeout=10)
    result = (folder / "result").read_text()
    if r.returncode or r.stderr or r.stdout or result != '[[0, "abc"], [0, ""]]':
        raise ValueError(f"rc={r.returncode}, result={result[:120]!r}, "
                         f"out={r.stdout[:120]!r}, err={r.stderr[:120]!r}")


def cases():
    for redirect in ("", "0<&-", "1>&-", "0<&- 1>&-"):
        yield f"host descriptors {redirect or 'open'}", descriptors, redirect
    yield "default exact", probe, ["head", "-c", str(LIMIT), "/dev/zero"], f"[0, {LIMIT}]"
    yield "default plus one", probe, ["head", "-c", str(LIMIT + 1), "/dev/zero"], error(LIMIT)
    yield "silent shell", probe, ["sh", "-c", "head -c 11000000 /dev/zero; exit 0"], error(LIMIT)
    yield "timed default over", probe, [["head", "-c", "11000000", "/dev/zero"], 10], error(LIMIT)
    yield "raise cap", probe, [["head", "-c", "11000000", "/dev/zero"], None, 11000000], "[0, 11000000]"
    yield "hard cap", probe, [["printf", "abc"], 10, HARD], 'text:[0, 3, "abc"]'
    # A command list has the existing argv shape of command plus argument.
    # Keep the missing executable probe in that shape so it reaches execvp.
    yield "missing command", probe, ["./no-such-command", "arg"], '[127, 0]'
    yield "signal", probe, ["sh", "-c", "kill -TERM $$"], "[-1, 0]"
    yield "timeout", probe, [["sh", "-c", "printf ab; exec sleep 3"], 0.5, 2], 'text:[-2, 2, "ab"]'
    yield "stdout closed before timeout", probe, [["sh", "-c", "exec 1>&-; exec sleep 3"], 0.5], "[-2, 0]"
    yield "binary", probe, [["printf", "a\\000z"], 5, 3.0], "[0, 3]"
    for secs in (None, 5):
        yield f"reap {secs}", reaped, secs
        for n in (1, 4096, 4097):
            for size in (n, n + 1):
                args = [["head", "-c", str(size), "/dev/zero"], secs, n]
                expected = f"[0, {n}]" if size == n else error(n)
                yield f"{size} bytes at cap {n} timeout {secs}", probe, args, expected
    for opts, kind in (([5, 0], "type_mismatch"), ([5, -1], "type_mismatch"),
                       ([None, "1"], "type_mismatch"), ([5, 1.5], "value"),
                       ([0, HARD + 1], "value"), ([1, 5, 7], "type_mismatch"),
                       (["5", 1], "type_mismatch")):
        yield f"reject {opts}", rejected, opts, kind
    for opts in ([], ["--json"], ["--trace-on-fail"], ["--trace-on-fail", "--json"]):
        yield f"--test {opts}", runner, opts


def main():
    planned = 40
    print(f"PLAN: {planned}")
    examined = failed = 0
    for name, check, *args in cases():
        examined += 1
        try:
            with tempfile.TemporaryDirectory(prefix="exec-3287-") as tmp:
                check(Path(tmp), *args)
        except (OSError, ValueError, subprocess.TimeoutExpired) as exc:
            print(f"FAIL: {name}: {exc}", flush=True)
            failed += 1
        else:
            print(f"PASS: {name}", flush=True)
    return int(examined != planned or failed != 0)


if __name__ == "__main__":
    sys.exit(main())
