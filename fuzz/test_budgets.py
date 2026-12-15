"""Run against the stdin driver or fuzz/fuzz_eigenscript_libfuzzer."""
from pathlib import Path
import subprocess
import sys
import tempfile
import textwrap

binary = sys.argv[1]
args = [binary]
if binary.endswith("_libfuzzer"):
    args.extend(["-runs=1", "-timeout=10", "-rss_limit_mb=3072"])

# Only a catch prints to stdout. An uncaught diagnostic on stderr or
# a process that exits cleanly without executing the handler must fail.
cases = {
    "empty": ("wait", "ch is channel of 1\nx is recv of ch"),
    "full": ("wait", "ch is channel of 1\nsend of [ch, 1]\nsend of [ch, 2]"),
    "sleep": ("wait", "usleep of 2000000000"),
    "handoff": ("wait", "ch is channel of 0\nsend of [ch, 1]"),
    "timed": ("wait", "ch is channel of 1\nrecv_timeout of [ch, 2000000]"),
    "join": ("wait", """define worker(ch) as:
    return recv of ch
h is spawn of [worker, channel of 1]
thread_join of h"""),
    # The worker catches its own loop budget and the main thread never
    # waits, so no wall-clock wait deadline races the loop (#3072). The
    # harness joins the worker after the input ends.
    "loop": ("loop", """define worker(i) as:
    try:
        loop while i < 5:
            i is i + 0
    catch e:
        print of e.message
h is spawn of [worker, 0]"""),
    "growth": ("memory", """s is "ab"
i is 0
loop while i < 64:
    s is s + s
    i is i + 1
print of (length of s)"""),
}

with tempfile.TemporaryDirectory() as tmp:
    for name, (budget, source) in cases.items():
        path = Path(tmp) / name
        path.write_text("try:\n" + textwrap.indent(source, "    ") +
                        "\ncatch e:\n    print of e.message\n")
        result = subprocess.run([*args, str(path)], capture_output=True,
                                text=True, timeout=12)
        if (result.returncode or f"sandbox {budget} budget exceeded" not in result.stdout
                or "Sanitizer" in result.stderr or "runtime error:" in result.stderr):
            sys.exit(f"{name} exited {result.returncode}\n{result.stdout}{result.stderr}")
        print(f"  PASS: {name} caught the {budget} budget")
