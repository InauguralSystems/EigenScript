#!/usr/bin/env python3
"""Diagnostic for #2686 (scratch branch only, never for merge).

Usage: diag_2686.py BASE.cg CAND.cg BASE_TREE CAND_TREE BASE_BIN CAND_BIN [INL_BASE INL_CAND]

Reads two cachegrind output files of the same workload, one from the base
build and one from the candidate build (both compiled with -g), and prints:
  1. total Ir of each, and the delta;
  2. the functions whose Ir differs, largest |delta| first;
  3. the source lines whose Ir differs, largest |delta| first.  Lines of a
     file that differs between the trees are matched by content (difflib),
     so an inserted function does not shift every later line;
  4. for the top lines of the top function, the instructions objdump -l
     attributes to that line in each binary;
  5. with INL_BASE/INL_CAND (stderr of a -fopt-info-inline-optimized build),
     the inlining decisions present in one build and not the other.
"""
import collections
import difflib
import os
import re
import subprocess
import sys


def parse_cg(path):
    fn_ir = collections.Counter()
    line_ir = collections.Counter()  # (file, line) -> Ir
    total = None
    fl = fn = None
    with open(path, errors='replace') as f:
        for raw in f:
            s = raw.rstrip('\n')
            if s.startswith(('fl=', 'fi=', 'fe=')):
                fl = s[3:]
            elif s.startswith('fn='):
                fn = s[3:]
            elif s.startswith('summary:'):
                total = int(s.split()[1])
            elif s[:1].isdigit():
                parts = s.split()
                if len(parts) >= 2:
                    ln, ir = int(parts[0]), int(parts[1])
                    fn_ir[fn] += ir
                    line_ir[(fl, ln)] += ir
    return total, fn_ir, line_ir


def norm(path, tree):
    if path is None:
        return '???'
    for pre in (tree.rstrip('/') + '/src/', tree.rstrip('/') + '/'):
        if path.startswith(pre):
            path = path[len(pre):]
            break
    while path.startswith('./'):
        path = path[2:]
    return path


def read_lines(tree, rel):
    for cand in (os.path.join(tree, 'src', rel), os.path.join(tree, rel)):
        if os.path.isfile(cand):
            with open(cand, errors='replace') as f:
                return f.read().split('\n')
    return None


_maps = {}


def line_map(rel, base_tree, cand_tree):
    """base line number (1-based) -> cand line number, or None if unmatched."""
    if rel in _maps:
        return _maps[rel]
    b = read_lines(base_tree, rel)
    c = read_lines(cand_tree, rel)
    m = None
    if b is not None and c is not None:
        if b == c:
            m = 'identity'
        else:
            m = {}
            sm = difflib.SequenceMatcher(None, b, c, autojunk=False)
            for tag, i1, i2, j1, j2 in sm.get_opcodes():
                if tag == 'equal':
                    for k in range(i2 - i1):
                        m[i1 + k + 1] = j1 + k + 1
    _maps[rel] = m
    return m


def main():
    a = sys.argv[1:]
    base_cg, cand_cg, base_tree, cand_tree, base_bin, cand_bin = a[:6]
    inl = a[6:8]
    bt, bfn, bln = parse_cg(base_cg)
    ct, cfn, cln = parse_cg(cand_cg)
    print(f'== totals: base {bt}  cand {ct}  delta {ct - bt:+d}')

    print('== functions with an Ir delta (|delta| >= 1000), largest first')
    keys = set(bfn) | set(cfn)
    rows = sorted(((cfn[k] - bfn[k], k) for k in keys), key=lambda r: -abs(r[0]))
    for d, k in rows:
        if abs(d) < 1000:
            break
        print(f'  {d:+12d}  base {bfn[k]:12d}  cand {cfn[k]:12d}  {k}')

    # Map base lines into candidate numbering.
    mapped = collections.Counter()
    unmatched = collections.Counter()
    for (fl, ln), ir in bln.items():
        rel = norm(fl, base_tree)
        m = line_map(rel, base_tree, cand_tree)
        if m == 'identity':
            mapped[(rel, ln)] += ir
        elif m is None:
            mapped[(rel, ln)] += ir  # file not readable in both: assume same numbering
        elif ln in m:
            mapped[(rel, m[ln])] += ir
        else:
            unmatched[(rel, ln)] += ir
    cmapped = collections.Counter()
    for (fl, ln), ir in cln.items():
        cmapped[(norm(fl, cand_tree), ln)] += ir

    print('== source lines with an Ir delta (|delta| >= 1000), candidate numbering, largest first')
    keys = set(mapped) | set(cmapped)
    lrows = sorted(((cmapped[k] - mapped[k], k) for k in keys), key=lambda r: -abs(r[0]))
    shown = []
    for d, k in lrows[:60]:
        if abs(d) < 1000:
            break
        rel, ln = k
        src = read_lines(cand_tree, rel)
        text = src[ln - 1].strip()[:90] if src and 0 < ln <= len(src) else ''
        print(f'  {d:+11d}  base {mapped[k]:11d}  cand {cmapped[k]:11d}  {rel}:{ln}  {text}')
        shown.append(k)
    if unmatched:
        print('== base lines with no content match in the candidate (Ir >= 1000)')
        for k, ir in sorted(unmatched.items(), key=lambda kv: -kv[1]):
            if ir < 1000:
                break
            src = read_lines(base_tree, k[0])
            text = src[k[1] - 1].strip()[:90] if src and 0 < k[1] <= len(src) else ''
            print(f'  base {ir:11d}  {k[0]}:{k[1]}  {text}')

    # Instructions per line of the top function, from objdump -l.
    if rows and abs(rows[0][0]) >= 1000:
        top_fn = rows[0][1]
        print(f'== instructions objdump -l attributes to the top delta lines, function {top_fn}')

        def by_line(binary, tree, mapping_to_cand):
            try:
                out = subprocess.run(['objdump', '-d', '-l', '--no-show-raw-insn',
                                      f'--disassemble={top_fn}', binary],
                                     capture_output=True, text=True, check=True).stdout
            except Exception as e:  # noqa: BLE001 - diagnostic only
                print(f'  objdump failed on {binary}: {e}')
                return {}
            groups = collections.defaultdict(list)
            loc = None
            for s in out.split('\n'):
                mloc = re.match(r'^(/\S+|\S+\.[ch]):(\d+)', s)
                if mloc:
                    rel = norm(mloc.group(1), tree)
                    ln = int(mloc.group(2))
                    if mapping_to_cand:
                        m = line_map(rel, base_tree, cand_tree)
                        if isinstance(m, dict):
                            ln = m.get(ln, -ln)
                    loc = (rel, ln)
                    continue
                mins = re.match(r'^\s+([0-9a-f]+):\s+(.*)$', s)
                if mins and loc:
                    ins = re.sub(r'#.*$', '', mins.group(2))
                    ins = re.sub(r'-?0x[0-9a-f]+\(%rip\)', 'X(%rip)', ins)
                    ins = re.sub(r'\b[0-9a-f]{4,}\b', 'X', ins)
                    ins = re.sub(r'<[^>]*>', '<>', ins)
                    groups[loc].append(ins.strip())
            return groups

        bg = by_line(base_bin, base_tree, True)
        cg = by_line(cand_bin, cand_tree, False)
        for k in shown[:12]:
            bi, ci = bg.get(k, []), cg.get(k, [])
            print(f'  -- {k[0]}:{k[1]}  instructions base {len(bi)} cand {len(ci)}')
            if bi != ci:
                diff = list(difflib.unified_diff(bi, ci, 'base', 'cand', lineterm='', n=2))
                for line in diff[:150]:
                    print('     ' + line)
                if len(diff) > 150:
                    print(f'     ... {len(diff) - 150} more diff lines not shown')
            else:
                print('     (identical instruction text)')

    if len(inl) == 2:
        print('== inlining decisions (-fopt-info-inline-optimized) present in one build only')

        def decisions(path):
            c = collections.Counter()
            with open(path, errors='replace') as f:
                for s in f:
                    m = re.search(r'optimized:\s+Inlin(?:ed|ing) (\S+?)/\d+ into (\S+?)/\d+', s)
                    if m:
                        c[(m.group(1), m.group(2))] += 1
            return c

        bd, cd = decisions(inl[0]), decisions(inl[1])
        print(f'  base decisions {sum(bd.values())}  cand decisions {sum(cd.values())}')
        for k in sorted(set(bd) | set(cd)):
            if bd[k] != cd[k]:
                print(f'  {k[0]} into {k[1]}: base {bd[k]} cand {cd[k]}')


if __name__ == '__main__':
    main()
