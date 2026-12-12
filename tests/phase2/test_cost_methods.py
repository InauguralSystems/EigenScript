#!/usr/bin/env python3
"""Check the hosted Phase 2 declaration schema and two-sided cost limits."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import sys

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import phase2_cost_declarations as costs


class CostDeclarations(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix='phase2-cost-methods-')
        self.root = Path(self.temporary.name)
        for name in ('tools', 'tests/phase2', 'bench'):
            (self.root / name).mkdir(parents=True, exist_ok=True)
        for name in ('tools/phase2_cost.sh', 'tools/phase2_cost_declarations.py',
                     'bench/check_regression.sh'):
            source = ROOT / name
            if source.is_file():
                shutil.copy2(source, self.root / name)
        (self.root / 'codspeed.yml').write_text('exec: ./src/eigenscript bench/scalar_loop.eigs\n')
        (self.root / 'bench/scalar_loop.eigs').write_text('')
        subprocess.run(['git', 'init', '-q', self.root], check=True)
        subprocess.run(['git', 'add', 'bench/scalar_loop.eigs'], cwd=self.root, check=True)

    def tearDown(self):
        self.temporary.cleanup()

    def declaration(self, ci='27.3'):
        (self.root / 'tests/phase2/cost_expect.txt').write_text(
            'bench/scalar_loop.eigs\tjit\t%s\tR5\thosted measurement\n' % ci)

    def run_gate(self, *args):
        return subprocess.run(['bash', self.root / 'tools/phase2_cost.sh', *args],
                              cwd=self.root, capture_output=True, text=True)

    def test_single_tier_export(self):
        self.declaration()
        result = self.run_gate('--declared', 'jit')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, 'bench/scalar_loop.eigs\t27.3\tR5\n')

    def test_all_export_retains_declared_tiers(self):
        self.declaration()
        table = self.root / 'tests/phase2/cost_expect.txt'
        table.write_text(table.read_text() +
                         'bench/scalar_loop.eigs\toff\t8.0\tR5\tmeasured off\n')
        result = self.run_gate('--declared', 'all')
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, 'bench/scalar_loop.eigs\tjit\t27.3\tR5\n'
                         'bench/scalar_loop.eigs\toff\t8.0\tR5\n')

    def test_ci_population_includes_both_tiers_even_if_undeclared(self):
        workload = 'tests/bench_probe.eigs'
        (self.root / workload).write_text('')
        with (self.root / 'codspeed.yml').open('a') as stream:
            stream.write('exec: ./src/eigenscript ' + workload + '\n')
        subprocess.run(['git', 'add', workload], cwd=self.root, check=True)
        (self.root / 'tests/phase2/cost_expect.txt').write_text(
            'bench/scalar_loop.eigs\toff\t8.0\tR5\tmeasured off\n'
            'tests/bench_probe.eigs\tjit\t2.0\tR5\tmeasured jit\n'
            'tests/bench_probe.eigs\toff\t4.0\tR5\tmeasured off\n')
        result = subprocess.run(['bash', self.root / 'bench/check_regression.sh', '--list-vs'],
                                cwd=self.root, capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
        self.assertEqual(result.stdout.splitlines(), ['bench/scalar_loop.eigs\tjit',
                         'bench/scalar_loop.eigs\toff', 'tests/bench_probe.eigs\tjit',
                         'tests/bench_probe.eigs\toff'])

    def run_row(self, base, cand):
        return subprocess.run(['python3', self.root / 'tools/phase2_cost_declarations.py',
                               '--row', 'bench/scalar_loop.eigs',
                               'jit', str(base), str(cand)], cwd=self.root,
                              capture_output=True, text=True)

    def test_exact_declared_boundaries(self):
        self.declaration('10.3')
        for cand, verdict in ((11030, 'DECLARED:'), (11031, 'REGRESSION:'),
                              (10980, 'DECLARED:'), (10979, 'STALE DECLARATION:')):
            with self.subTest(cand=cand):
                result = self.run_row(10000, cand)
                self.assertEqual(result.returncode, int(verdict != 'DECLARED:'), result.stdout + result.stderr)
                self.assertIn(verdict, result.stdout)
                self.assertIn('max_ci=+10.3%', result.stdout)

    def test_undeclared_rows_have_only_the_hosted_upper_limit(self):
        (self.root / 'tests/phase2/cost_expect.txt').write_text('')
        for cand, verdict in ((1, 'ok:'), (10500, 'ok:'), (10501, 'REGRESSION:')):
            with self.subTest(cand=cand):
                result = self.run_row(10000, cand)
                self.assertEqual(result.returncode, int(verdict != 'ok:'), result.stdout + result.stderr)
                self.assertIn(verdict, result.stdout)
                self.assertIn('max_ci=+5%', result.stdout)

    def test_schema_rejects_invalid_columns_and_legacy_shape(self):
        good = 'bench/scalar_loop.eigs\tjit\t27.3\tR5\tmeasured\n'
        bad = [good.replace('\t27.3', ''), good.replace('\t27.3', '\t27.0\t27.3'),
               good + good, good.replace('jit', 'unknown'), good.replace('R5', 'R0'),
               good.replace('measured', '')]
        bad.extend(good.replace('27.3', value) for value in ('NaN', 'Infinity', ''))
        for text in bad:
            with self.subTest(text=text):
                with self.assertRaises(ValueError):
                    costs.parse_declarations(text)
        with self.assertRaises(ValueError):
            costs.parse_declarations(good, {'bench/missing.eigs'})

    def test_negative_maximum_has_same_two_sided_verdicts(self):
        table = costs.parse_declarations(
            'bench/scalar_loop.eigs\tjit\t-1\tR5\tbelow reference\n')
        for cand, verdict in ((9895, 'ok'), (9901, 'OVER'), (9849, 'STALE')):
            with self.subTest(cand=cand):
                self.assertEqual(costs.assess_row(
                    table, 'bench/scalar_loop.eigs', 'jit', 10000, cand)[2], verdict)


if __name__ == '__main__':
    if '--self-test' in sys.argv:
        sys.argv.remove('--self-test')
    unittest.main(verbosity=2)
