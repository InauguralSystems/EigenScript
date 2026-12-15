#!/usr/bin/env python3
"""#1763: compare formatting and local-index bytecode with the BASE binary.

The committed fixture records its producer. Capture is deliberately separate
from this checker: this command only reads expected bytes.
"""
import argparse
import difflib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent


def text_source(rows):
    lines = []
    for row in rows:
        lines.extend([f'x is {row["input"]}', 'print of (num_type of x)',
                      'print of x', 'print of f"{x}"', 'print of (str of x)'])
    return '\n'.join(lines) + '\n'


def run(binary, source, dump=False):
    env = os.environ.copy()
    # Fixed formatting environment, including when called from a replay suite.
    for key in list(env):
        if key.startswith('EIGS_'):
            del env[key]
    env.update(LC_ALL='C', EIGS_STRICT='0')
    if dump:
        # Compare the index lowering under the fixture's full observation mode.
        env['EIGS_OBS_FORCE'] = '1'
        env['EIGS_DUMP_BC'] = '1'
    return subprocess.run([str(binary), str(source)], env=env,
                          capture_output=True, timeout=60, check=False)


def compare(label, expected, actual):
    if actual == expected:
        print(f'PASS: {label}: byte equality with base')
        return True
    print(f'FAIL: {label}: differs from base')
    print(''.join(difflib.unified_diff(expected.decode().splitlines(True),
                                     actual.decode(errors='replace').splitlines(True),
                                     fromfile='base', tofile='candidate')), end='')
    return False


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=Path)
    args = parser.parse_args()
    binary = args.binary.resolve()
    data = json.loads((HERE / 'fixtures/float_int_exact_base.json').read_text())
    rows = data['num_text']
    if len(rows) != 22 or any(len(row['output']) != 3 for row in rows):
        raise ValueError('expected all 22 float inputs and three text routes')
    ok = True
    with tempfile.TemporaryDirectory(prefix='eigs-exact-') as tmp:
        source = Path(tmp) / 'num_text.eigs'
        source.write_text(text_source(rows))
        result = run(binary, source)
        expected = ''.join('float\n' + ''.join(x + '\n' for x in row['output'])
                           for row in rows).encode()
        ok &= compare('eigs_num_text (22 FLOAT inputs x 3 routes)', expected, result.stdout)
        if result.returncode or result.stderr:
            print(f'FAIL: formatting process rc={result.returncode}')
            print(result.stderr.decode(errors='replace'), end='')
            ok = False
    result = run(binary, HERE / 'fixtures/float_int_exact_index.eigs', dump=True)
    ok &= compare('literal_index_u16 (8 local indices)',
                  data['bytecode_stdout'].encode(), result.stdout)
    ok &= compare('literal_index_u16 stderr', data['bytecode_stderr'].encode(), result.stderr)
    if result.returncode:
        print(f'FAIL: bytecode process rc={result.returncode}')
        ok = False
    print('float-int-exact: ' + ('PASS' if ok else 'FAIL'))
    return 0 if ok else 1


if __name__ == '__main__':
    sys.exit(main())
