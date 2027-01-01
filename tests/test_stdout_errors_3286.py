"""#3286: lost stdout must be visible at the write, flush or CLI boundary."""
import errno
import os
from pathlib import Path
import resource
import signal
import subprocess
import sys
import tempfile
from textwrap import indent


BINARY = Path(sys.argv[1]).resolve()
ENV = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
ENV["LC_ALL"] = "C"
WRITE = 'write of "result\\n"\n'
FLUSH = WRITE + 'flush of null\n'
PRINT = 'print of "result"\n'
LARGE = '''s is "abcd"
for i in range of 16:
    s is s + s
write of s
'''
AFTER = 'eprint of "unexpected success"\n'
FULL = Path("/dev/full").exists()
FULL_ERROR = os.strerror(errno.ENOSPC if FULL else errno.EFBIG)
RESULTS = []


def close_stdout():
    os.close(1)


def limit_file():
    signal.signal(signal.SIGXFSZ, signal.SIG_DFL)
    resource.setrlimit(resource.RLIMIT_FSIZE, (0, 0))


def run(source, **options):
    return subprocess.run([str(BINARY), "-e", source], env=ENV, timeout=20,
                          stderr=subprocess.PIPE, text=True, **options)


def check(name, result, code, diagnostic="", first_line=False, stdout=None):
    text = result.stderr
    if first_line:
        matched = (text.startswith(diagnostic + "\n") and "unexpected success" not in text
                   and "Sanitizer" not in text and "runtime error:" not in text)
    else:
        matched = text == diagnostic
    ok = result.returncode == code and matched and result.stdout == stdout
    RESULTS.append(ok)
    print("PASS:" if ok else "FAIL:", name)
    if not ok:
        print(f"  expected rc={code}, stderr={diagnostic!r}, stdout={stdout!r}")
        print(f"  got rc={result.returncode}, stderr={text[:512]!r}, stdout={result.stdout!r}")


def caught(source):
    return "try:\n" + indent(source + AFTER, "    ") + (
        'catch e:\n    eprint of (e.kind + "|" + e.message)\n')


def failed_outputs(output):
    def fail(source):
        return run(source, stdout=output, preexec_fn=None if FULL else limit_file)

    for name, source, line in (("print", PRINT, 1), ("write", LARGE, 4), ("flush", FLUSH, 2)):
        message = f"{name}: stdout write failed: {FULL_ERROR}"
        check(f"{name} raises io", fail(caught(source)), 0, f"io|{message}\n")
        check(f"{name} stops the script", fail(source + AFTER), 1,
              f"Error <eval>:{line}: {message}", first_line=True)
    for code in (None, 0, 7):
        ending = "" if code is None else f"exit of {code}\n"
        check(f"last flush with exit {code}", fail(WRITE + ending),
              1 if code is None else code, f"Error: stdout flush failed: {FULL_ERROR}\n")


def closed_pipes():
    reader, writer = os.pipe()
    os.close(reader)
    try:
        for name, source in (("write", LARGE), ("flush", FLUSH)):
            check(f"{name} default broken pipe", run(source, stdout=writer), -signal.SIGPIPE)
            check(f"{name} ignored broken pipe",
                  run(caught(source), stdout=writer, restore_signals=False), 0,
                  f"io|{name}: stdout write failed: {os.strerror(errno.EPIPE)}\n")
        check("ignored broken pipe at exit", run(WRITE, stdout=writer, restore_signals=False),
              1, f"Error: stdout flush failed: {os.strerror(errno.EPIPE)}\n")
    finally:
        os.close(writer)


def main():
    planned = 18
    print(f"PLAN: {planned}")
    with open("/dev/full", "wb") if FULL else tempfile.TemporaryFile() as output:
        failed_outputs(output)
    check("closed stdout without output", run("x is 1", preexec_fn=close_stdout), 0)
    check("closed stdout with buffered output", run(WRITE, preexec_fn=close_stdout),
          1, f"Error: stdout flush failed: {os.strerror(errno.EBADF)}\n")
    closed_pipes()
    for name, source in (("explicit", FLUSH), ("automatic", WRITE)):
        result = run(source, stdout=subprocess.PIPE)
        check(f"{name} flush preserves output", result, 0, stdout="result\n")
    return 0 if len(RESULTS) == planned and all(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
