"""Compare rethrow, wrapping and replay on the same physical source."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

source = """define origin() as:
    items is [1]
    print of items[9]
define boundary() as:
    try:
        origin of null
    catch e:
        throw of PAYLOAD
boundary of null
"""
wrapper = '{"kind": "service", "message": "request failed", "cause": e}'
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / 'frames.eigs'
    for payload in ['e', wrapper]:
        path.write_text(source.replace('PAYLOAD', payload))
        expected = (f'index_range: index 9 out of range (list length 1)\n'
                    f'  at origin ({path}:3)\n  at boundary ({path}:6)\n'
                    f'  at <module> ({path}:9)\n')
        if payload == wrapper:
            expected += ('Caused by:\nservice: request failed\n'
                         f'  at boundary ({path}:8)\n  at <module> ({path}:9)\n')
        for mode in [dict(EIGS_JIT_OFF='1'), dict(EIGS_JIT_ENTRY_THRESHOLD='1'),
                     dict(EIGS_JIT_OSR_THRESHOLD='1', EIGS_JIT_ENTRY_THRESHOLD='1')]:
            for key in ['EIGS_TRACE', 'EIGS_REPLAY']:
                env = {**os.environ, **mode, key: tmp + '/trace'}
                run = subprocess.run([sys.argv[1], path], env=env, capture_output=True, text=True)
                assert run.returncode == 1 and run.stderr == expected, run
        report = subprocess.run([sys.argv[1], '--json', path], text=True, capture_output=True)
        data = json.loads(report.stderr)
        assert report.returncode == 1 and data['version'] == 2
        if payload == wrapper:
            assert data['code'] == 'service' and data['line'] == 8
            data = data['cause']
        assert data['code'] == 'index_range' and data['line'] == 3
        assert [f['function'] for f in data['frames']] == ['origin', 'boundary', '<module>']
    path.write_text(source.replace('PAYLOAD', wrapper).replace(
        '\nboundary of null', '\ntry:\n    boundary of null\ncatch outer:\n    print of outer.cause.frames[0].function'))
    def check_stdout(expected):
        run = subprocess.run([sys.argv[1], path], capture_output=True, text=True)
        assert run.returncode == 0 and not run.stderr and run.stdout == expected, run

    check_stdout('origin\n')
    path.write_text(source.replace('throw of PAYLOAD',
        'w is {"removed": 1, "kind": "service", "message": "failed", "cause": e}\n'
        '        dict_remove of [w, "removed"]\n        throw of w').replace(
        '\nboundary of null', '\ntry:\n    boundary of null\ncatch outer:\n    print of outer.cause.frames[0].function'))
    check_stdout('origin\n')
    path.write_text("""define worker() as:
    return 1 // 0
t is task_spawn of worker
try:
    task_join of t
catch e:
    print of e.frames[0].function
define fail() as:
    throw of "boom"
h is spawn of fail
try:
    thread_join of h
catch e:
    print of e
""")
    run = subprocess.run([sys.argv[1], path], capture_output=True, text=True)
    assert run.returncode == 0 and run.stdout == 'worker\nboom\n', run
    assert 'Sanitizer' not in run.stderr and 'runtime error:' not in run.stderr, run
print('PASS: rethrow, cause access and oldest-first frames across tiers and replay')

# An import suspends its caller like a call. Both diagnostics must point at
# the import even when the previous call left a different line in the frame.
with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp).resolve()
    broken = root / 'broken.eigs'
    middle = root / 'middle.eigs'
    top = root / 'top.eigs'
    broken.write_text('xs is [1]\nprint of xs[5]\n')
    middle.write_text('xs is []\nappend of [xs, 1]\nimport broken\n')
    for prefix, statement, callers in [
        ('', 'import broken', []),
        ('x is []\nappend of [x, 1]\ny is 2\n\n', 'import broken', []),
        ('define load() as:\n    x is 1\n    import broken\n', 'load of null',
         [('load', top, 3)]),
        ('x is 1\n', 'import middle', [('<module>', middle, 3)]),
    ]:
        line = prefix.count('\n') + 1
        top.write_text(prefix + statement + '\n')
        run = subprocess.run([sys.argv[1], top], capture_output=True, text=True)
        expected = [('<module>', broken, 2), *callers, ('<module>', top, line)]
        assert 'Sanitizer' not in run.stderr and 'runtime error:' not in run.stderr, run
        frames = [s for s in run.stderr.splitlines() if s.startswith('  at ')]
        assert run.returncode == 1 and not run.stdout and frames == [
            f'  at {name} ({file}:{n})' for name, file, n in expected
        ], run

        top.write_text(prefix + f'try:\n    {statement}\ncatch e:\n    print of (json_encode of e.frames)\n')
        run = subprocess.run([sys.argv[1], top], capture_output=True, text=True)
        assert run.returncode == 0 and not run.stderr, run
        caught = [(f['function'], Path(f['file']), f['line']) for f in json.loads(run.stdout)]
        assert caught == [*expected[:-1], ('<module>', top, line + 1)], caught
print('PASS: import sites in printed tracebacks and caught frames')
