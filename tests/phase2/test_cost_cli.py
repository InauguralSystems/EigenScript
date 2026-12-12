#!/usr/bin/env python3
"""Exercise #1826 through the CLI. Give the profiler deterministic counts and faults."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
WORKLOAD = 'bench/probe.eigs'
TARGET = f'exec: ./src/eigenscript {WORKLOAD}\n'

# Keep the real workload discovery, binary checks, log reads and comparison.
# The stand-in accepts the gate's cachegrind invocation, including its tier.
PROFILER = r'''#!/bin/sh
set -eu
while [ "$#" -gt 2 ]; do
    case "$1" in --cachegrind-out-file=*) output=${1#*=} ;; esac
    shift
done
count=10000
if [ "${1##*/}" = cand ]; then
    case "$PROBE" in
        crash) kill -TERM "$$" ;;
        timeout) printf 'summary: %s\n' "$count" > "$output"; exec sleep 5 ;;
        no-log) exit 0 ;;
        bad-log) count=0 ;;
        bad-stderr) printf '\377' >&2 ;;
        stdout) echo different ;;
        stderr) echo different >&2 ;;
        crlf) printf 'result\r\n' >&2 ;;
        boundary) count=10030 ;;
        cheaper) count=5000 ;;
        both) count=10031 ;;
        jit) if [ -z "${EIGS_JIT_OFF:-}" ]; then count=10031; fi ;;
        off) if [ "${EIGS_JIT_OFF:-}" = 1 ]; then count=10031; fi ;;
    esac
elif [ "$PROBE" = crlf ]; then
    printf 'result\n' >&2
fi
printf 'summary: %s\n' "$count" > "$output"
'''


class CostCLI(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix='cost-cli-')
        self.addCleanup(tmp.cleanup)
        root = self.root = Path(tmp.name).resolve()
        for name in ('bin', 'tools', 'tests/phase2', 'bench'):
            (root / name).mkdir(parents=True)
        for name in ('tools/phase2_cost.sh', 'tools/phase2_cost_declarations.py'):
            shutil.copy2(ROOT / name, root / name)
        self.gate = root / 'tools/phase2_cost.sh'
        self.cost = root / 'tests/phase2/cost_expect.txt'
        self.oracle = root / 'tests/phase2/oracle_expect.txt'
        self.cost.touch()
        self.oracle.touch()
        self.targets = root / 'codspeed.yml'
        self.targets.write_text(TARGET)
        (root / WORKLOAD).touch()
        # Isolate even the missing-profiler case from an installed valgrind.
        for cmd in ('bash', 'dirname', 'git', 'nm', 'python3', 'sleep'):
            (root / 'bin' / cmd).symlink_to(shutil.which(cmd))
        self.profiler = root / 'bin/valgrind'
        self.profiler.write_text(PROFILER)
        self.profiler.chmod(0o755)
        for binary in ('base', 'cand'):
            shutil.copy2(shutil.which('true'), root / binary)
        self.env = {k: v for k, v in os.environ.items() if not k.startswith('GIT_')}
        self.env.update(PATH=str(root / 'bin'), TMPDIR=str(root),
                        GIT_CEILING_DIRECTORIES=str(root.parent), PYTHONUTF8='1')
        for args in (('init', '-q'), ('add', WORKLOAD)):
            subprocess.run(['git', *args], cwd=root, env=self.env, check=True)

    def check(self, expected, *args, probe='clean'):
        result = subprocess.run(['bash', self.gate, *(args or ('base', 'cand'))],
                                env=dict(self.env, PROBE=probe), cwd=self.root,
                                timeout=8, capture_output=True, text=True)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        self.assertNotIn('Traceback', result.stderr)
        if expected == 2:
            # argparse also exits 2. A usage error must never satisfy a fault.
            self.assertIn('phase2-cost: FAIL:', result.stderr)
        return result.stdout

    def test_both_tiers_without_declarations(self):
        self.cost.unlink()
        self.oracle.unlink()
        for probe in ('boundary', 'cheaper'):
            with self.subTest(probe=probe):
                self.assertIn('over_0.3pct=0 PASS', self.check(0, probe=probe))
        # Even an unreadable ledger must have no bearing on the local report.
        self.cost.write_bytes(b'\xff')
        for probe, tiers in (('jit', ['jit']), ('off', ['off']), ('both', ['jit', 'off'])):
            with self.subTest(probe=probe):
                out = self.check(1, probe=probe)
                self.assertIn(f'over_0.3pct={len(tiers)} FAIL', out)
                for tier in tiers:
                    self.assertRegex(out, rf'(?m)^bench/probe\.eigs\s+{tier}\s+.*OVER')

    def test_measurement_failures(self):
        for probe in ('crash', 'no-log', 'bad-log', 'bad-stderr', 'stdout', 'stderr', 'crlf'):
            with self.subTest(probe=probe):
                self.check(2, probe=probe)
        self.profiler.unlink()
        self.check(2)

    def test_timeout(self):
        # Shorten only the wait in the scratch copy. The real subprocess
        # still has to time out and its exception reach the CLI handler.
        source = self.gate.read_text()
        self.assertEqual(source.count('timeout=900'), 1)
        self.gate.write_text(source.replace('timeout=900', 'timeout=0.2'))
        self.check(2, probe='timeout')

    def test_bad_binary(self):
        binary = self.root / 'cand'
        binary.chmod(0o644)
        self.check(2)
        binary.unlink()
        self.check(2)
        binary.write_text('#!/bin/sh\nexit 0\n')
        binary.chmod(0o755)
        self.check(2)
        # Simulate nm reporting a sanitized binary.
        shutil.copy2(self.root / 'base', binary)
        nm = self.root / 'bin/nm'
        nm.unlink()
        nm.write_text('#!/bin/sh\necho "  U __asan_init"\n')
        nm.chmod(0o755)
        self.check(2)

    def test_workload_discovery(self):
        for content in ('', 'exec: wrong ' + WORKLOAD, TARGET + 'exec: ./src/eigenscript bench/ghost.eigs'):
            with self.subTest(content=content):
                self.targets.write_text(content)
                self.check(2)
        self.targets.unlink()
        self.check(2)
        self.targets.write_text(TARGET)
        shutil.rmtree(self.root / '.git')
        self.check(2)

    def test_declaration_modes(self):
        self.cost.unlink()
        self.oracle.unlink()
        self.check(2, '--declared', 'all')
        self.cost.write_text('malformed\n')
        self.check(2, '--declared', 'all')
        self.check(1, '--final')
        self.cost.write_text('')
        self.check(2, '--final')
        self.oracle.write_text('remaining\n')
        self.check(1, '--final')
        self.oracle.write_text('')
        self.check(0, '--final')


if __name__ == '__main__':
    if '--self-test' in sys.argv:
        sys.argv.remove('--self-test')
    unittest.main(verbosity=2)
