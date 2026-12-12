"""A parse may suppress its own diagnostics, never another thread's report."""

import json
from pathlib import Path
import subprocess
import sys
import tempfile


# Release the worker just before parsing 32768 statements. Its undefined
# name is intentional. A short parse could finish before the worker reports
# and miss the bug, so scale the delay down with the source from #2693.
# The smaller input also limits memory use in the sanitizer shards.
SYNC = r'''define bad(c) as:
    local v is recv of c
    usleep of 4000
    return nothing_here + v
c is channel of 1
s is "a is 1\n"
for i in (range of 15):
    s is s + s
h is spawn of [bad, c]
send of [c, 1]
print of ({operation})
try:
    thread_join of h
catch e:
    print of ["joined", e.kind]
'''
WORKER = """Error sync.eigs:4: undefined variable 'nothing_here'
     4 |     return nothing_here + v
       |            ^
  at bad (sync.eigs:4)
"""

# Trigger the lexer and the parser separately. Check the failure reaches
# the caller, both before spawning and while two workers repeat the calls.
QUIET = '''define probe(src) as:
    for i in (range of 100):
        if try_parse of src:
            return "accepted"
        local r is sandbox_run of src
        if r.ok or r.error.kind != "parse":
            return "sandbox"
        if {check_eval}:
            try:
                eval of src
                return "evaluated"
            catch e:
                if e.kind != "parse":
                    return e.kind
    return "quiet"
print of (probe of "@")
print of (probe of "x is (")
a is spawn of [probe, "@"]
b is spawn of [probe, "x is ("]
print of (thread_join of a)
print of (thread_join of b)
'''

# The jump exceeds the bytecode offset limit. This diagnostic originates
# in chunk.c, outside the parser and compiler's usual error paths.
JUMP = r'''s is "    a is 1\n"
for i in (range of 15):
    s is s + s
r is sandbox_run of ("x is 1\nif x == 2:\n" + s)
print of [r.ok, r.error.kind]
'''


def run(binary, directory, name, source, flags, expected_stdout):
    (directory / name).write_text(source, encoding="utf-8")
    result = subprocess.run([binary, *flags, name], cwd=directory, timeout=30,
                            capture_output=True, text=True)
    if result.returncode or result.stdout != expected_stdout:
        raise AssertionError((name, flags, result.returncode, result.stdout, result.stderr))
    return result.stderr


def main(binary, directory):
    for operation, flags in [('try_parse of s', []), ('(sandbox_run of s).ok', []),
                             ('(eval of s) == 1', ['--json'])]:
        err = run(binary, directory, 'sync.eigs', SYNC.format(operation=operation),
                  flags, 'true\n["joined", "undefined_name"]\n')
        if flags:
            diagnostic = json.loads(err)
            if (diagnostic['code'] != 'undefined_name' or diagnostic['file'] != 'sync.eigs'
                    or diagnostic['line'] != 4):
                raise AssertionError((operation, err))
        elif err != WORKER:
            raise AssertionError((operation, err))

    for name, source, flags, expected in [
            ('quiet.eigs', QUIET.format(check_eval="false"), [], 'quiet\n' * 4),
            ('quiet.eigs', QUIET.format(check_eval="true"), ['--json'], 'quiet\n' * 4),
            ('jump.eigs', JUMP, [], '[false, "parse"]\n')]:
        err = run(binary, directory, name, source, flags, expected)
        if err:
            raise AssertionError((name, err))
    print("PASS: parse diagnostics stay local and worker reports reach stderr")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        main(Path(sys.argv[1]).resolve(), Path(tmp))
