"""Check the strict builtin failure in #2475 after its caller has warmed up."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


class WarmBuiltinDiagnostic(unittest.TestCase):
    def test_callee_location(self):
        default_binary = Path(__file__).resolve().parents[1] / 'src/eigenscript'
        binary = Path(os.environ.get('EIGS', default_binary)).resolve()
        backend = subprocess.check_output([binary, '--build-info'], text=True, timeout=15).strip()
        self.assertIn(backend, ('jit-backend=none', 'jit-backend=x86-64'))
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / 'warm.eigs'
            source.write_text('define f(a) as:\n'
                              '    return abs of a\n'
                              'for warm in range of 80:\n'
                              '    f of 0.5\n'
                              'f of "bad"\n')
            expected = [f'Error {source}:2: abs: expected a number',
                        '     2 |     return abs of a',
                        '       |                ^',
                        f'  at f ({source}:2)',
                        f'  at <module> ({source}:5)']
            tape = Path(tmp) / 'trace.eigst'
            tiers = {'interpreter': {'EIGS_JIT_OFF': '1'}, 'default': {},
                     'osr': {'EIGS_JIT_OSR_THRESHOLD': '1'}, 'trace': {'EIGS_TRACE': str(tape)}}
            base = {k: v for k, v in os.environ.items() if not k.startswith('EIGS_')}
            for tier, settings in tiers.items():
                with self.subTest(tier=tier):
                    env = dict(base, EIGS_STRICT='1', **settings)
                    result = subprocess.run([binary, source], env=dict(env, EIGS_JIT_DEBUG='1'),
                                            capture_output=True, text=True, timeout=15)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertEqual(result.stdout, '')
                    lines = result.stderr.splitlines()
                    compiled = [line for line in lines if line.startswith('[jit] compiled ')]
                    compiled_f = any(line.startswith('[jit] compiled f: entry=0 ') for line in compiled)
                    self.assertEqual(compiled_f, backend != 'jit-backend=none' and tier != 'interpreter',
                                     result.stderr)
                    self.assertEqual(lines[len(compiled):], expected)
                    if tier == 'trace':
                        self.assertGreater(tape.stat().st_size, 0)

                    result = subprocess.run([binary, '--json', source], env=env,
                                            capture_output=True, text=True, timeout=15)
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertEqual(result.stdout, '')
                    error = json.loads(result.stderr)
                    self.assertEqual([error[k] for k in ('code', 'message', 'line', 'column')],
                                     ['type_mismatch', 'abs: expected a number', 2, 16])


if __name__ == '__main__':
    unittest.main()
