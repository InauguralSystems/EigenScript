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
    assert subprocess.check_output([sys.argv[1], path], text=True) == 'origin\n'
print('PASS: rethrow, cause access and oldest-first frames across tiers and replay')
