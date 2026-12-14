#!/usr/bin/env python3
"""Implicit integer narrowing is a compile error over the census universe (#2639).

Every unit of tools/float_int_census.py (its sources() and flags_for(), so the
two gates judge one universe) is compiled by clang with -fsyntax-only and

    -Werror=shorten-64-to-32 -Werror=implicit-int-conversion

and nothing else enabled. Prints one verdict line,

    int-narrowing: units=<n> diagnostics=<n>

and exits 1 on any diagnostic, on a unit clang could not compile, or on an
empty universe. A narrowing that is meant goes through EIGS_NARROW
(src/int_narrow.h), which checks the value at run time.

-Wsign-conversion is not enabled (decision recorded on #2639): about 190
sites, nearly all a size_t length meeting an int index, where the value is
non-negative by construction. Enabling it would mean a cast or a helper at
each, which the explicit-cast rule of #2639 would then have to review.

--selftest runs the real check over planted units: one with each kind of
narrowing must be refused, and a clean unit must pass.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import float_int_census as census  # noqa: E402

# The build's language standard and warning-error flags (tools/werror_flags.txt).
HOME_FLAGS = (ROOT / "tools/werror_flags.txt").read_text().split()
FLAGS = ["-Wno-everything", "-Werror=shorten-64-to-32", "-Werror=implicit-int-conversion"]
# clang prints an -Werror=X diagnostic as "error: ... [-Werror,-WX]".
DIAG = re.compile(r"^(\S+?):(\d+):(\d+): error: .*\[-Werror,(-W[\w-]+)\]$", re.M)


def check(units, flags_for, clang=None):
    """Return (units compiled, diagnostics, failures)."""
    clang = clang or os.environ.get("CLANG", "clang")
    compiled, diags, failures = 0, [], []
    with tempfile.TemporaryDirectory() as scratch:
        overlay = lsp_overlay(units, Path(scratch))
        for unit in units:
            cmd = [clang, *flags_for(unit), *overlay, *FLAGS, "-fsyntax-only", str(unit)]
            p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
            found = DIAG.findall(p.stderr)
            diags.extend(found)
            errors = len(re.findall(r": (?:fatal )?error: ", p.stderr))
            # Any other error means the unit was not fully checked.
            if (p.returncode != 0) != bool(found) or errors != len(found):
                failures.append((unit, p.stderr[-2000:]))
            else:
                compiled += 1
    return compiled, diags, failures


def lsp_overlay(units, scratch):
    """eigenlsp.c includes a header the build generates; a clean checkout
    lacks it, so generate it aside and map it in, as the census does."""
    missing = ROOT / "src/lsp_stdlib_index.h"
    if missing.exists() or not any(Path(u).name == "eigenlsp.c" for u in units):
        return []
    header = scratch / "lsp_stdlib_index.h"
    p = subprocess.run(["bash", "tools/gen_lsp_stdlib_index.sh", str(header)], cwd=ROOT,
                       capture_output=True, text=True)
    if p.returncode:
        sys.exit(f"gen_lsp_stdlib_index.sh failed ({p.returncode}):\n{p.stderr}")
    overlay = scratch / "overlay.json"
    overlay.write_text(json.dumps({"version": 0, "roots": [{"type": "file",
        "name": str(missing), "external-contents": str(header)}]}))
    return ["-ivfsoverlay", str(overlay)]


def report(compiled, diags, failures):
    for f, line, col, flag in diags:
        try:
            f = str(Path(f).resolve().relative_to(ROOT))
        except ValueError:
            pass  # outside the repo (a selftest plant): print the path as clang gave it
        print(f"implicit narrowing: {f}:{line}:{col} [{flag}]", file=sys.stderr)
    for unit, err in failures:
        print(f"clang failed for {unit}:\n{err}", file=sys.stderr)
    print(f"int-narrowing: units={compiled} diagnostics={len(diags)}")
    return 1 if diags or failures or compiled == 0 else 0


def selftest():
    plants = {
        "shorten.c": ("long wide(void);\nint narrow(void) { return wide(); }\n", 1),
        "implicit.c": ("unsigned char narrow(int x) { return x; }\n", 1),
        "clean.c": ("long wide(long x) { return x; }\n", 0),
    }
    bad = 0
    with tempfile.TemporaryDirectory() as d:
        for name, (text, want) in plants.items():
            unit = Path(d) / name
            unit.write_text(text)
            compiled, diags, failures = check([unit], lambda _u: HOME_FLAGS)
            ok = compiled == 1 and not failures and len(diags) == want
            print(f"{'PASS' if ok else 'FAIL'}: {name}: {len(diags)} diagnostic(s), want {want}")
            bad += not ok
        # EIGS_NARROW itself: each case runs in its own process; "refuse"
        # means it reached eigs_narrow_refuse (exit 3), "ok" that it printed
        # the converted value unchanged.
        cases = [("uint8_t", "255", "ok"), ("uint8_t", "256", "refuse"),
                 ("int", "-1L", "ok"), ("size_t", "-1", "refuse"),
                 ("int", "2147483648LL", "refuse"), ("uint16_t", "65535", "ok")]
        prog = Path(d) / "narrow.c"
        prog.write_text(
            '#include <stdint.h>\n#include <stddef.h>\n#include <stdio.h>\n'
            '#include <stdlib.h>\n#include <string.h>\n#include "int_narrow.h"\n'
            'void eigs_narrow_refuse(const char *w, const char *f, int l)'
            ' { (void)w; (void)f; (void)l; exit(3); }\n'
            'int main(int argc, char **argv) { (void)argc;\n'
            + "".join(f'  if (!strcmp(argv[1], "{i}")) {{ long long v = {x};'
                      f' printf("%lld\\n", (long long)EIGS_NARROW({t}, v)); }}\n'
                      for i, (t, x, _w) in enumerate(cases))
            + '  return 0; }\n')
        exe = Path(d) / "narrow"
        cc = os.environ.get("CLANG", "clang")
        p = subprocess.run([cc, *HOME_FLAGS, "-I", str(ROOT / "src"), str(prog), "-o", str(exe)],
                           capture_output=True, text=True)
        if p.returncode:
            print(f"FAIL: EIGS_NARROW probe did not build:\n{p.stderr}")
            bad += 1
        else:
            for i, (t, x, want) in enumerate(cases):
                r = subprocess.run([str(exe), str(i)], capture_output=True, text=True)
                got = ("refuse" if r.returncode == 3 else
                       "ok" if r.returncode == 0 and r.stdout.strip() == str(eval(x.rstrip("L"))) else
                       f"rc={r.returncode} out={r.stdout.strip()!r}")
                ok = got == want
                print(f"{'PASS' if ok else 'FAIL'}: EIGS_NARROW({t}, {x}): {got}, want {want}")
                bad += not ok
    print(f"int-narrowing selftest: {'all passed' if not bad else f'{bad} failed'}")
    return 1 if bad else 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    return report(*check(list(census.sources()), census.flags_for))


if __name__ == "__main__":
    sys.exit(main())
