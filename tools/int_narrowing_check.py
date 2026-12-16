#!/usr/bin/env python3
"""Implicit and explicit integer narrowing is a compile error over the census universe (#2639).

Every Makefile profile is checked over its float_int_census.py units.
Standalone census units retain their own flags. Clang runs with -fsyntax-only and

    -Werror=shorten-64-to-32 -Werror=implicit-int-conversion

and the same invocation dumps Clang's AST. Explicit IntegralCast nodes that
reduce width or change signedness are errors even for constant operands.
Prints one verdict line per profile,

    int-narrowing: profile=<name> units=<n> diagnostics=<n>

and exits 1 on any diagnostic, on a unit clang could not compile, or on an
empty universe. A narrowing that is meant goes through EIGS_NARROW
(src/int_narrow.h), which checks the value at run time.

-Wsign-conversion is not enabled (decision recorded on #2639): about 190
sites, nearly all a size_t length meeting an int index, where the value is
non-negative by construction. Enabling it would mean a cast or a helper at
each, which the explicit-cast rule of #2639 would then have to review.

--selftest runs the real check over planted units: one with each kind of
narrowing must be refused, and a clean unit must pass. Mutate a checked
pair one site at a time and require the exact physical site to be reported.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shlex
import shutil
import signal
import subprocess
import sys
import tempfile
from concurrent.futures import ProcessPoolExecutor
from functools import lru_cache
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import float_int_census as census  # noqa: E402

# The build's language standard and warning-error flags (tools/werror_flags.txt).
HOME_FLAGS = (ROOT / "tools/werror_flags.txt").read_text().split()
FLAGS = ["-Wno-everything", "-Werror=shorten-64-to-32", "-Werror=implicit-int-conversion"]
# clang prints an -Werror=X diagnostic as "error: ... [-Werror,-WX]".
DIAG = re.compile(r"^(\S+?):(\d+):(\d+): error: .*\[-Werror,(-W[\w-]+)\]$", re.M)


@lru_cache(maxsize=None)
def integer_types(clang, flags):
    """Use the unit's target ABI, including char signedness and long width."""
    p = subprocess.run([clang, *flags, "-dM", "-E", "-x", "c", "-"], input="",
                       cwd=ROOT, capture_output=True, text=True, check=True)
    macros = dict(re.findall(r"^#define (\w+) (\S+)$", p.stdout, re.M))
    byte = int(macros["__CHAR_BIT__"])
    types = {"char": (byte, "__CHAR_UNSIGNED__" in macros), "_Bool": (1, True)}
    for name in ("char", "short", "int", "long", "long long", "__int128"):
        key = name.strip("_").upper().replace(" ", "_")
        if name == "__int128" and "__SIZEOF_INT128__" not in macros:
            continue
        bits = byte if name == "char" else byte * int(macros[f"__SIZEOF_{key}__"])
        types["signed char" if name == "char" else name] = (bits, False)
        types["unsigned " + name] = (bits, True)
    return types


def integer_shape(name, types):
    name = re.sub(r"\b(?:const|volatile|restrict)\s+", "", name)
    match = re.fullmatch(r"(unsigned )?_BitInt\((\d+)\)", name)
    if match:
        return int(match[2]), bool(match[1])
    return types.get(name)


def explicit_casts(tree, unit, types, source_root):
    """Check physical spelling sites, including header and macro bodies.

    No name-based exemption, even inside EIGS_NARROW arguments. Its overflow
    builtin needs no explicit cast. Refuse unclassified integer types (e.g.
    enums whose compatible type the JSON dump does not specify).
    """
    census.annotate_locations(tree, unit)
    stack = [tree]
    while stack:
        node = stack.pop()
        stack.extend(node.get("inner", ()))
        if node.get("kind") != "CStyleCastExpr" or node.get("castKind") != "IntegralCast":
            continue
        begin = node["range"]["begin"]
        loc = begin.get("spellingLoc", begin)
        path = Path(loc["_file"])
        path = (ROOT / path).resolve()
        if not path.is_relative_to(source_root):
            continue
        src, dst = (n["type"].get("desugaredQualType", n["type"]["qualType"])
                    for n in (node["inner"][0], node))
        before, after = (integer_shape(t, types) for t in (src, dst))
        if not before or not after or before[0] > after[0] or before[1] != after[1]:
            yield str(path), loc["_line"], loc["col"], f"{src} -> {dst}"


def check(units, flags_for, clang=None, source_root=ROOT / "src"):
    """Return (units compiled, diagnostics, failures)."""
    clang = clang or os.environ.get("CLANG", "clang")
    compiled, diags, failures = 0, [], []
    with tempfile.TemporaryDirectory() as scratch:
        overlay = lsp_overlay(units, Path(scratch))
        for unit in units:
            flags = tuple(flags_for(unit))
            cmd = [clang, *flags, *overlay, *FLAGS, "-fsyntax-only",
                   "-Xclang", "-ast-dump=json", str(unit)]
            p = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
            found = DIAG.findall(p.stderr)
            diags.extend(found)
            errors = len(re.findall(r": (?:fatal )?error: ", p.stderr))
            # Any other error means the unit was not fully checked.
            if (p.returncode != 0) != bool(found) or errors != len(found):
                failures.append((unit, p.stderr[-2000:]))
            else:
                types = integer_types(clang, flags)
                diags.extend(explicit_casts(json.loads(p.stdout), unit, types, source_root))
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


def report(profile, compiled, diags, failures):
    for f, line, col, flag in diags:
        try:
            f = str(Path(f).resolve().relative_to(ROOT))
        except ValueError:
            pass  # outside the repo (a selftest plant): print the path as clang gave it
        kind = "implicit" if flag.startswith("-W") else "explicit"
        print(f"{kind} narrowing: {f}:{line}:{col} [{flag}]", file=sys.stderr)
    for unit, err in failures:
        print(f"clang failed for {unit}:\n{err}", file=sys.stderr)
    print(f"int-narrowing: profile={profile} units={compiled} diagnostics={len(diags)}", flush=True)
    return 1 if diags or failures or compiled == 0 else 0


def selftest():
    plants = {
        "shorten.c": ("long wide(void);\nint narrow(void) { return wide(); }\n", 1),
        "implicit.c": ("unsigned char narrow(int x) { return x; }\n", 1),
        "width.c": ("typedef unsigned long U; unsigned f(U x){return (unsigned)x;}", 1),
        "sign.c": ("int f(unsigned x){return (int)x;}", 1),
        "wider-sign.c": ("unsigned long f(int x){return (unsigned long)x;}", 1),
        "macro.c": ("#define BYTE(x) ((unsigned char)(x))\n"
                    "int f(int x){return BYTE(x) + BYTE(1);}", 2),
        "nested.c": ('#include "int_narrow.h"\n'
                     'int f(long x){return EIGS_NARROW(int, (int)x);}', 1),
        "wide.c": ("long f(int x){return (long)x;}", 0),
        "header.c": ('#include "plant.h"\n', 1),
        "clean.c": ("long wide(long x) { return x; }\n", 0),
    }
    flags = [*HOME_FLAGS, "-I", str(ROOT / "src")]
    bad = 0
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "plant.h").write_text(
            '#line 1 "/usr/include/decoy.h"\nint f(long x){return (int)x;}\n')
        for name, (text, want) in plants.items():
            unit = Path(d) / name
            unit.write_text(text)
            compiled, diags, failures = check([unit], lambda _u: flags,
                                              source_root=Path(d).resolve())
            ok = compiled == 1 and not failures and len(diags) == want
            print(f"{'PASS' if ok else 'FAIL'}: {name}: {len(diags)} diagnostic(s), want {want}")
            bad += not ok
        # A same-function control catches both undercounting and a detector
        # that reports the enclosing macro or function instead of the cast.
        unit = Path(d).resolve() / "pair.c"
        pair = ('#include "int_narrow.h"\nvoid pair(long x, int y) {\n'
                '  (void)EIGS_NARROW(int, x);\n'
                '  (void)EIGS_NARROW(unsigned, y);\n}\n')
        for line, dest, arg in [(0, "", ""), (3, "int", "x"), (4, "unsigned", "y")]:
            mutant = pair.replace(f"EIGS_NARROW({dest}, {arg})", f"({dest}){arg}")
            unit.write_text(mutant)
            compiled, diags, failures = check([unit], lambda _u: flags, source_root=unit.parent)
            sites = [(f, row, col) for f, row, col, _ in diags]
            want = [(str(unit), line, 9)] if line else []
            ok = compiled == 1 and not failures and sites == want
            label = f"mutant on line {line}" if line else "checked pair"
            print(f"{'PASS' if ok else 'FAIL'}: {label}: {sites}, want {want}")
            bad += not ok

        # EIGS_NARROW itself: each case runs in its own process; "refuse"
        # means it printed the site diagnostic and aborted, "ok" that it printed
        # the converted value unchanged.
        cases = [("int8_t", "127", "ok"), ("int8_t", "128", "refuse"),
                 ("uint8_t", "255", "ok"), ("uint8_t", "256", "refuse"),
                 ("int", "-1L", "ok"), ("size_t", "-1", "refuse"),
                 ("int", "2147483648LL", "refuse"), ("uint16_t", "65535", "ok")]
        prog = Path(d) / "narrow.c"
        prog.write_text(
            '#include <stdint.h>\n#include <stddef.h>\n#include <stdio.h>\n'
            '#include <stdlib.h>\n#include <string.h>\n#include "int_narrow.h"\n'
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
                r = subprocess.run([str(exe), str(i)], cwd=d, capture_output=True, text=True)
                got = ("refuse" if r.returncode == -signal.SIGABRT and
                       "narrow.c:" in r.stderr and "does not fit" in r.stderr else
                       "ok" if r.returncode == 0 and r.stdout.strip() == str(eval(x.rstrip("L"))) else
                       f"rc={r.returncode} out={r.stdout.strip()!r}")
                ok = got == want
                print(f"{'PASS' if ok else 'FAIL'}: EIGS_NARROW({t}, {x}): {got}, want {want}")
                bad += not ok
    print(f"int-narrowing selftest: {'all passed' if not bad else f'{bad} failed'}")
    return 1 if bad else 0


def profiles():
    census_units = set(census.sources())
    remaining = census_units.copy()
    rows = census.make_value("narrowing-profiles").splitlines()
    if not rows:
        sys.exit("no Makefile profiles")
    # Minimal Debian Clang installs omit compiler-rt headers. Search the
    # build compiler's ASan interface only after Clang's own system headers.
    gcc = shutil.which("gcc")
    fallback = []
    if gcc:
        include = subprocess.check_output([gcc, "-print-file-name=include"], text=True).strip()
        if (Path(include) / "sanitizer/asan_interface.h").is_file():
            fallback = ["-idirafter", include]
    for row in rows:
        name, sources, flags = row.split("|")
        units = sorted(census_units.intersection(ROOT / s for s in sources.split()))
        if not units or not flags:
            sys.exit(f"incomplete Makefile profile: {name}")
        remaining.difference_update(units)
        args = shlex.split(flags)
        if any("address" in arg.removeprefix("-fsanitize=").split(",")
               for arg in args if arg.startswith("-fsanitize=")):
            args.extend(fallback)
        yield name, units, args
    if remaining:
        yield "standalone", sorted(remaining), None


def check_profile(profile):
    name, units, flags = profile
    return name, *check(units, census.flags_for if flags is None else lambda _: flags)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--selftest", action="store_true")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    # Bound concurrent JSON ASTs even on large CI hosts.
    status = 0
    with ProcessPoolExecutor(max_workers=min(4, os.cpu_count() or 1)) as pool:
        for result in pool.map(check_profile, profiles()):
            status |= report(*result)
    return status


if __name__ == "__main__":
    sys.exit(main())
