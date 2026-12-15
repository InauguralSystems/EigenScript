"""Entry occupies one frame and deep(0) occupies another."""
import os
from pathlib import Path
import resource
import subprocess
import sys
import tempfile

source = """define deep(n) as:
    if n == 0:
        return 0
    return 1 + (deep of (n - 1))
print of (deep of LAST)
try:
    print of (deep of NEXT)
catch e:
    print of [e.kind, e.message]
print of (deep of 1)
"""
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / 'depth.eigs'
    for limit in [None, 3, 32768]:
        size = limit or 4096
        path.write_text(source.replace('LAST', str(size - 2)).replace('NEXT', str(size - 1)))
        args = ['--max-call-depth', str(limit)] if limit else []
        for mode in [dict(EIGS_JIT_OFF='1'), dict(EIGS_JIT_ENTRY_THRESHOLD='1')]:
            run = subprocess.run([sys.argv[1], *args, path], env={**os.environ, **mode},
                                 capture_output=True, text=True)
            assert run.returncode == 0 and not run.stderr and run.stdout == f'{size-2}\n["limit", "call stack overflow"]\n1\n', run
    # Keep three caller operands live per level. This crosses the initial
    # operand capacity before exhausting the live frame allowance.
    path.write_text(source.split('print of')[0].replace(
        'return 1 + (deep of (n - 1))', 'return 1 + (2 + (3 + (deep of (n - 1))))') +
        'print of (deep of 25000)\n')
    for mode in [dict(EIGS_JIT_OFF='1'), dict(EIGS_JIT_ENTRY_THRESHOLD='1')]:
        run = subprocess.run([sys.argv[1], '--max-call-depth', '32768', path],
                             env={**os.environ, **mode}, capture_output=True, text=True)
        assert run.returncode == 0 and not run.stderr and run.stdout == '150000\n', run
    # A host with an unlimited stack may legitimately complete 6000 calls.
    # Bound these child processes to a normal stack without raising a smaller limit.
    soft, hard = resource.getrlimit(resource.RLIMIT_STACK)
    if soft == resource.RLIM_INFINITY or soft > 8 * 1024 * 1024:
        resource.setrlimit(resource.RLIMIT_STACK, (8 * 1024 * 1024, hard))
    callback = """define viamap(n) as:
    if n == 0:
        return 0
    local r is sort_by of [[n - 1], viamap]
    return 1 + r[0]
"""
    caught = """define attempt(n) as:
    try:
        return viamap of n
    catch e:
        return e.kind
print of (attempt of 6000)
h is spawn of [attempt, 6000]
print of (thread_join of h)
print of (attempt of 3)
"""
    for mode in [dict(EIGS_JIT_OFF='1'), dict(EIGS_JIT_ENTRY_THRESHOLD='1')]:
        def run_callback(body):
            path.write_text(callback + body)
            return subprocess.run([sys.argv[1], '--max-call-depth', '32768', path],
                                  env={**os.environ, **mode}, capture_output=True, text=True)
        run = run_callback('print of (viamap of 6000)\n')
        assert run.returncode == 1 and 'call stack overflow' in run.stderr, run
        run = run_callback(caught)
        assert run.returncode == 0 and not run.stderr and run.stdout == 'limit\nlimit\n3\n', run
    for bad in ['', '0', '-1', '+1', ' 1', '1x', '32769', '9'*100]:
        run = subprocess.run([sys.argv[1], '--max-call-depth', bad, path], capture_output=True)
        assert run.returncode == 2 and not run.stdout and run.stderr == b'--max-call-depth requires an integer from 1 to 32768\n', run
print('PASS: configured and default live-frame limits, unwind, reuse and CLI validation')
