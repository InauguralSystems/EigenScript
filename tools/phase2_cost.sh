#!/usr/bin/env bash
# Operator report (#1826): run tools/phase2_cost.sh BASE CAND by hand.
# Supply a fresh origin/main build (or the branch's merge-base with it)
# made on the same host with the same toolchain as CAND. Compare release
# Ir for every in-repo CodSpeed workload with JIT on and off. No declaration
# applies to this comparison. Exit 0 within +0.3%, 1 if any row exceeds it,
# 2 if we cannot compare (including mismatched results and timeouts).
# --n6-text is for binaries that print numbers differently, e.g. across
# f685b613 (#1776). For a base at or after it use the byte-strict default.
#
# Only the hosted bench job enforces the two-sided declarations against
# the named pre-number-model reference (#2443). Its helpers are:
# --population     list the workload and tier pairs from codspeed.yml
# --declared TIER  list workload, max_ci and recover_round for jit or off
#                  (--declared all includes tier as the second field)
# --final checks both release ledgers. A nonempty ledger exits 1, as does
# a failed --self-test. Invalid usage and missing inputs exit 2.
set -eu
cd "$(dirname "$0")/.."
exec python3 - "$@" <<'PY'
import argparse
import math
import struct
from decimal import Decimal
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path.cwd() / 'tools'))

THRESHOLD_PCT = Decimal('0.3')
# N6 is an explicit cost-only comparison mode. Corpus diffs remain exact.
# Legacy unadorned integer text can denote an integral float; allow its .0 or
# scientific repr only when conversion retains its exact integer value.
NUMBER = re.compile(rb'(?<![A-Za-z_0-9.])[+-]?(?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?(?![A-Za-z_0-9.])')
INTEGER = re.compile(rb'[+-]?[0-9]+')


def elapsed_text(out):
    # Existing cost-gate exception: only numeric fields immediately before ms.
    return re.sub(rb'\b[0-9]+(?:\.[0-9]+)?ms\b', b'<elapsed>ms', out)


def output_tokens(text):
    matches = list(NUMBER.finditer(text))
    parts, end = [], 0
    for match in matches:
        parts.append(text[end:match.start()])
        end = match.end()
    return parts + [text[end:]], [match.group() for match in matches]


def compare_result_text(old, new, n6_text=False):
    if not n6_text:
        if old != new:
            raise ValueError('strict byte comparison differs')
        return 0
    before, a = output_tokens(old)
    after, b = output_tokens(new)
    if before != after or len(a) != len(b):
        raise ValueError('non-numeric bytes, numeric positions or token count differ')
    changed = 0
    for ordinal, (left, right) in enumerate(zip(a, b), 1):
        where = 'numeric token %d: ' % ordinal
        x, y = float(left), float(right)
        if not math.isfinite(x) or not math.isfinite(y):
            raise ValueError(where + 'non-finite decimal token')
        old_bits, new_bits = struct.pack('>d', x), struct.pack('>d', y)
        if old_bits != new_bits:
            raise ValueError(where + 'binary64 value/sign bits differ')
        if left == right:
            continue
        if INTEGER.fullmatch(right):
            raise ValueError(where + 'exact integer text changed or float became integer')
        if INTEGER.fullmatch(left) and int(x) != int(left):
            raise ValueError(where + 'integer-to-float conversion loses exact digits')
        if right != repr(y).encode('ascii'):
            raise ValueError(where + 'changed float text is not Python repr')
        changed += 1
    return changed


def output_self_test():
    good = [
        (b'answer=[3, 0.10000000000000001]\n', b'answer=[3.0, 0.1]\n'),
        (b'x=1e+15\n', b'x=1000000000000000.0\n'),
        (b'x=-0\n', b'x=-0.0\n'),
        (b'x=9007199254740994\n', b'x=9007199254740994.0\n'),
        (b'x=10000000000000000\n', b'x=1e+16\n'),
        (b'x=3 time=1.5ms\n', b'x=3.0 time=999ms\n'),
    ]
    bad = [
        ('value', b'x=1.0\n', b'x=1.0000000000000002\n'),
        ('float-to-int-kind', b'x=3.0\n', b'x=3\n'),
        ('integer-digits', b'x=9007199254740993\n', b'x=9007199254740992\n'),
        ('integer-precision', b'x=9007199254740993\n', b'x=9007199254740992.0\n'),
        ('int64-precision', b'x=9223372036854775807\n', b'x=9.223372036854776e+18\n'),
        ('integer-spelling', b'x=3\n', b'x=03\n'),
        ('signed-zero-erased', b'x=-0.0\n', b'x=0.0\n'),
        ('signed-zero-added', b'x=0\n', b'x=-0.0\n'),
        ('noncanonical-float', b'x=0.10000000000000001\n', b'x=0.100000000000000010\n'),
        ('non-finite-decimal', b'x=1e+308\n', b'x=1e+309\n'),
        ('non-numeric', b'answer=3\n', b'wrong=3.0\n'),
        ('missing-token', b'x=[3, 4]\n', b'x=[3.0]\n'),
        ('extra-token', b'x=3\n', b'x=[3.0, 4.0]\n'),
        ('position', b'x=3 y=4\n', b'x=4.0 y=3.0\n'),
        ('non-finite-text', b'x=inf\n', b'x=nan\n'),
    ]
    for old, new in good:
        if compare_result_text(elapsed_text(old), elapsed_text(new), True) <= 0:
            raise ValueError('self-test positive did not compare a changed token')
    for label, old, new in bad:
        try:
            compare_result_text(elapsed_text(old), elapsed_text(new), True)
        except ValueError:
            continue
        raise ValueError('self-test plant survived: ' + label)
    # The default remains byte strict, including the permitted N6 changes.
    try:
        compare_result_text(good[0][0], good[0][1])
    except ValueError:
        pass
    else:
        raise ValueError('self-test strict comparison accepted N6 text')
    identical = b'x=3 0.10000000000000001\n'
    for n6_text in (False, True):
        if compare_result_text(identical, identical, n6_text) != 0:
            raise ValueError('self-test unchanged text failed')
        if compare_result_text(elapsed_text(b'x=3 time=1.25ms\n'),
                               elapsed_text(b'x=3 time=999ms\n'), n6_text) != 0:
            raise ValueError('self-test elapsed milliseconds handling failed')
    print('phase2-cost-self-test: positive=%d rejected=%d strict=PASS elapsed=PASS PASS' % (len(good), len(bad)))


root = Path.cwd()


def population():
    local_workload = re.compile(r'(?:bench/[^/]+|tests/bench_[^/]+)\.eigs')
    workloads = set()
    for line in (root / 'codspeed.yml').read_text().splitlines():
        m = re.match(r'\s*exec:\s*(.*)', line)
        if not m:
            continue
        argv = shlex.split(m[1])
        local = [p for p in argv if local_workload.fullmatch(p)]
        if local:
            if len(local) != 1 or argv[-2:] != ['./src/eigenscript', local[0]]:
                raise ValueError('unsupported local CodSpeed command: ' + m[1])
            workloads.add(local[0])
    if not workloads:
        raise ValueError('no in-repo CodSpeed workloads')
    # The execution list has one home; tracked sources anchor its coverage.
    tracked = subprocess.check_output(['git', 'ls-files', '-z'], cwd=root).decode().split('\0')
    expected = {p for p in tracked if local_workload.fullmatch(p)}
    if workloads != expected:
        raise ValueError('CodSpeed workload coverage missing=%s stale=%s' %
                         (sorted(expected - workloads), sorted(workloads - expected)))
    return [(workload, tier) for workload in sorted(workloads) for tier in ('jit', 'off')]


def measure(binary, workload, tier, prefix):
    env = {k: v for k, v in os.environ.items() if not k.startswith('EIGS_')}
    if tier == 'off':
        env['EIGS_JIT_OFF'] = '1'
    with Path(str(prefix) + '.stdout').open('wb') as stdout, \
         Path(str(prefix) + '.stderr').open('wb') as stderr:
        command = ['valgrind', '--tool=cachegrind', '--cache-sim=no', '--branch-sim=no',
                   '--cachegrind-out-file=' + str(prefix) + '.cg', binary, workload]
        run = subprocess.run(command, cwd=root, env=env, stdin=subprocess.DEVNULL,
                             stdout=stdout, stderr=stderr, timeout=900)
    if run.returncode:
        raise RuntimeError(f'{workload} {tier} {binary} rc={run.returncode} (see {prefix})')
    summary = re.findall(r'^summary:\s*(\d+)\s*$', Path(str(prefix) + '.cg').read_text(), re.M)
    if len(summary) != 1 or int(summary[0]) <= 0:
        raise ValueError('missing/ambiguous Ir: ' + str(prefix))
    out = elapsed_text(Path(str(prefix) + '.stdout').read_bytes())
    # Validate UTF-8 without universal-newline translation in the byte comparison.
    err = Path(str(prefix) + '.stderr').read_bytes().decode('utf-8')
    return int(summary[0]), out, re.sub(r'^==\d+==.*\n?', '', err, flags=re.M).encode()


def compare(args, rows):
    if not shutil.which('valgrind'):
        raise ValueError('valgrind is required')
    bins = [str(Path(p).resolve(strict=True)) for p in (args.base, args.cand)]
    for binary in bins:
        if not os.access(binary, os.X_OK):
            raise ValueError('not executable: ' + binary)
        symbols = subprocess.run(['nm', '-D', binary], capture_output=True, text=True, check=True).stdout
        if re.search(r'__(?:asan|ubsan|tsan)', symbols):
            raise ValueError('sanitizer binary: ' + binary)
    logdir = Path(tempfile.mkdtemp(prefix='phase2-cost-'))
    print(f'phase2-cost: source=codspeed.yml workloads={len(rows) // 2} tiers=2 '
          f'max=+{THRESHOLD_PCT}% logs={logdir}', flush=True)
    if args.n6_text:
        print('phase2-cost: output_compare=n6-text (exact values/bits, exact integer digits, Python repr)', flush=True)
    over = 0
    for workload, tier in rows:
        name = workload.replace('/', '_') + '.' + tier
        base, out_a, err_a = measure(bins[0], workload, tier, logdir / (name + '.base'))
        cand, out_b, err_b = measure(bins[1], workload, tier, logdir / (name + '.cand'))
        try:
            changed = compare_result_text(out_a, out_b, args.n6_text)
            changed += compare_result_text(err_a, err_b, args.n6_text)
        except (ValueError, OverflowError) as error:
            raise ValueError(f'output differs: {workload} {tier}: {error} (see {logdir})') from error
        if args.n6_text and changed:
            print(f'phase2-cost: n6-text workload={workload} tier={tier} changed_tokens={changed}', flush=True)
        difference = (cand - base) * 100
        above = difference > THRESHOLD_PCT * base
        over += above
        print(f'{workload:34} {tier:3} base={base:12} cand={cand:12} delta={difference / base:+.4f}% '
              f'max=+{THRESHOLD_PCT}% {"OVER" if above else "ok"}', flush=True)
    print(f'phase2-cost: workloads={len(rows) // 2} rows={len(rows)} over_{THRESHOLD_PCT}pct={over} '
          f'{"FAIL" if over else "PASS"}')
    return int(over != 0)


def main():
    ap = argparse.ArgumentParser(prog='tools/phase2_cost.sh')
    ap.add_argument('--n6-text', action='store_true',
                    help='cost only: allow exact-value Python-repr float text changes; integer digits stay exact')
    ap.add_argument('--self-test', action='store_true',
                    help='one-time output-comparator calibration; runs no workload or build')
    ap.add_argument('--final', action='store_true',
                    help='require empty cost_expect.txt and oracle_expect.txt before a release is cut')
    ap.add_argument('--declared', choices=('jit', 'off', 'all'),
                    help='print validated declarations (workload, max_ci, recover_round); all includes tier as field 2')
    ap.add_argument('--population', action='store_true',
                    help='print each CodSpeed-derived workload and tier as TSV')
    ap.add_argument('base', nargs='?')
    ap.add_argument('cand', nargs='?')
    args = ap.parse_args()
    modes = sum(map(bool, (args.self_test, args.final, args.declared, args.population, args.base)))
    if modes != 1 or bool(args.base) != bool(args.cand) or (args.n6_text and not args.base):
        ap.error('supply [--n6-text] BASE CAND, --final, --population, --declared TIER or --self-test')
    if args.self_test:
        try:
            output_self_test()
        except (AssertionError, ValueError, OverflowError) as error:
            print('phase2-cost-self-test: FAIL: ' + str(error), file=sys.stderr)
            return 1
        return 0
    if args.final:
        for ledger in ('tests/phase2/cost_expect.txt', 'tests/phase2/oracle_expect.txt'):
            if (root / ledger).read_bytes():
                print('phase2-cost: FAIL: --final requires an empty ' + ledger, file=sys.stderr)
                return 1
        print('phase2-cost: final declarations=0 oracle_declarations=0 PASS')
        return 0
    rows = population()
    if args.population:
        for workload, tier in rows:
            print(workload, tier, sep='\t')
        return 0
    if args.declared:
        from phase2_cost_declarations import parse_declarations
        text = (root / 'tests/phase2/cost_expect.txt').read_text()
        declarations = parse_declarations(text, {workload for workload, _ in rows})
        for (workload, tier), declaration in sorted(declarations.items()):
            if args.declared in (tier, 'all'):
                fields = [workload, tier] if args.declared == 'all' else [workload]
                print(*fields, declaration.max_ci, declaration.recover_round, sep='\t')
        return 0
    return compare(args, rows)


# A failed measurement must never look like a measured regression.
try:
    sys.exit(main())
except Exception as error:
    print('phase2-cost: FAIL: ' + str(error), file=sys.stderr)
    sys.exit(2)
PY
