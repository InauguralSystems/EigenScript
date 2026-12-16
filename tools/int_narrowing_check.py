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
import hashlib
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


def check(units, flags_for, clang=None, source_root=ROOT / "src", overlay=None):
    """Return (units compiled, diagnostics, failures)."""
    clang = clang or os.environ.get("CLANG", "clang")
    compiled, diags, failures = 0, [], []
    with tempfile.TemporaryDirectory() as scratch:
        if overlay is None:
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


def rel8_selftest(cc, directory):
    # Compile the actual definitions in isolation, including on hosts where
    # the x86 emitter is disabled. Refuse a missing or ambiguous definition.
    jit = (ROOT / "src/jit.c").read_text()
    probe = directory / "rel8.c"
    exe = directory / "rel8"
    source = '#include "int_narrow.h"\n'
    for name in ("patch_forward_rel8", "patch_rel8_to"):
        body, = re.findall(r"^static void " + name + r"\(.*?^\}", jit, re.M | re.S)
        source += body + "\n"
    probe.write_text(source + """
int main(int argc, char **argv) {
    uint8_t buf[130] = {42};
    if (argc != 3) return 2;
    int aborted = 0, span = atoi(argv[2]);
    if (*argv[1] == 'f')
        patch_forward_rel8(buf, buf + 1 + span);
    else
        patch_rel8_to(buf, buf + 1 + span, &aborted);
    return span == 127 ? (aborted || buf[0] != 127)
                       : (aborted != 1 || buf[0] != 42);
}
""")
    subprocess.run([cc, *HOME_FLAGS, "-I", str(ROOT / "src"), str(probe), "-o", str(exe)],
                   check=True)
    bad = 0
    for kind in ("forward", "to"):
        for span in (127, 128):
            p = subprocess.run([str(exe), kind, str(span)], cwd=directory,
                               capture_output=True, text=True)
            if kind == "forward" and span == 128:
                ok = (p.returncode == -signal.SIGABRT and "rel8.c:" in p.stderr
                      and "int8_t from" in p.stderr and "does not fit" in p.stderr)
            else:
                ok = p.returncode == 0
            print(f"{'PASS' if ok else 'FAIL'}: rel8 {kind} {span}")
            bad += not ok
    return bad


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
        bad += rel8_selftest(cc, Path(d))
    print(f"int-narrowing selftest: {'all passed' if not bad else f'{bad} failed'}")
    return 1 if bad else 0


def recipe_rows(variants):
    """Ask make to expand real commands, even when objects are up to date."""
    hooks = re.findall(r"^([\w.-]+-hooks):", (ROOT / "Makefile").read_text(), re.M)
    if not hooks:
        sys.exit("no test hook targets")
    for name, targets in [("aux", ["lsp", "dap"]),
                          *((t.removesuffix("-hooks").removesuffix("-test"), [t])
                            for t in sorted(set(hooks)))]:
        commands = subprocess.check_output(
            ["make", "--no-print-directory", "-Bn", "CC=narrow-cc", *targets],
            cwd=ROOT, text=True)
        groups = {}
        for line in commands.replace("\\\n", " ").splitlines():
            if not line.startswith("narrow-cc "):
                continue
            argv = shlex.split(line)[1:]
            sources = [s for s in argv if s.startswith("src/") and s.endswith(".c")]
            if not sources:
                continue  # link only
            out = argv.index("-o")
            del argv[out:out + 2]
            flags = tuple(a for a in argv if not a.endswith(".c") and
                          a not in ("-c", "-MMD", "-MP") and not a.startswith(("-l", "-Wl,", "-pie")))
            groups.setdefault(flags, set()).update(sources)
        if not groups:
            sys.exit(f"no runtime compile commands for {targets}")
        # A hook binary can also link ordinary variant objects.
        extra = [(flags, sources) for flags, sources in groups.items()
                 if not sources <= variants.get(flags, set())]
        if not extra and name != "aux":
            sys.exit(f"no distinct compile commands for {targets}")
        for i, (flags, sources) in enumerate(extra or groups.items()):
            label = name if not i else f"{name}-{i}"
            yield f"{label}|{' '.join(sorted(sources))}|{shlex.join(flags)}"


# These switches are not independent runtime build profiles.
EXCLUDED = {
    "EIGS_ASAN_POOL_POISON": "derived from the compiler's address sanitizer feature",
    "EIGS_BORROW_GUARD": "derived from the compiler's address sanitizer feature",
    "EIGS_JIT_ENABLED": "derived from architecture, freestanding and JIT_FORCE_OFF",
    "EIGS_SLOT_CHECKS": "derived from sanitizer and slot checking flags",
    "EIGENSCRIPT_EIGSSLOT_UNION_DEFINED": "shared typedef guard",
    "EIGENSCRIPT_EXT_AUTH": "default definition only, no conditional implementation",
    "EIGS_MINI_STANDARD_NAMES": "consumer libc aliases, standalone census uses prefixed names",
    "EIGS_TEST_FORCE_PORTABLE_GEOM": "portable geometry test override only",
}


def check_defines(rows):
    # Inspect both sides independently. Include project switches even before
    # a recipe uses them, and non-project names supplied by build scripts.
    build = subprocess.run(["git", "grep", "-h", "-e", "-D", "--", "*Makefile*",
                            "*.mk", "*.sh", "*.py", "*.yml", "*.yaml", "*.cmake"],
                           cwd=ROOT, text=True, capture_output=True, check=True)
    supplied = set(re.findall(r"-D\s*([a-zA-Z_]\w*)", build.stdout))
    gates = set()
    for path in (ROOT / "src").rglob("*"):
        if path.suffix not in (".h", ".c", ".inc"):
            continue
        source = path.read_text().replace("\\\n", "")
        source = re.sub(r"/\*.*?\*/|//[^\n]*", "", source, flags=re.S)
        for expr in re.findall(r"^\s*#\s*(?:if|elif)(?:n?def)?\b(.*)", source, re.M):
            for symbol in re.findall(r"\b[A-Za-z_]\w*", expr):
                if symbol in supplied or (symbol.startswith(("EIGS_", "EIGENSCRIPT_"))
                                          and not symbol.endswith("_H")):
                    gates.add(symbol)
    mapped = set()
    for name, units, flags in rows:
        for unit in units:
            args = flags if flags is not None else census.flags_for(unit)
            mapped.update(re.findall(r"(?:^|\s)-D\s*(\w+)", " ".join(args)))
    missing = gates - mapped - EXCLUDED.keys()
    if missing:
        sys.exit("unmapped narrowing defines: " + ", ".join(sorted(missing)))


def profiles():
    census_units = set(census.sources())
    remaining = census_units.copy()
    rows = census.make_value("narrowing-profiles").splitlines()
    if not rows:
        sys.exit("no Makefile profiles")
    variants = {}
    for row in rows:
        _, sources, flags = row.split("|")
        variants.setdefault(tuple(shlex.split(flags)), set()).update(sources.split())
    rows.extend(recipe_rows(variants))
    rows.append(subprocess.check_output(
        ["bash", "tools/freestanding_check.sh", "--print-runtime-profile"],
        cwd=ROOT, text=True).strip())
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
        if name == "release":
            yield "measure-stack", units, [*args, "-DEIGS_MEASURE_STACK"]
            yield "jit-off", units, [*args, "-DEIGENSCRIPT_JIT_FORCE_OFF=1"]
    if remaining:
        yield "standalone", sorted(remaining), None


def check_unit(job):
    """Share clean AST verdicts only within one unit and compiler mode.

    Keep line markers and all non-define flags. Always parse the original
    source so diagnostics retain physical macro and header locations.
    """
    unit, variants = job
    clang = os.environ.get("CLANG", "clang")
    clean = set()
    results = []
    with tempfile.TemporaryDirectory() as scratch:
        overlay = lsp_overlay([unit], Path(scratch))
        for name, flags in variants:
            mode = tuple(f for f in flags if not f.startswith("-D"))
            p = subprocess.run([clang, *flags, *overlay, *FLAGS, "-E", str(unit)],
                               cwd=ROOT, capture_output=True)
            key = mode, hashlib.sha256(p.stdout).digest()
            if not p.returncode and not p.stderr and key in clean:
                result = (1, [], [])
            else:
                result = check([unit], lambda _: flags, clang, overlay=overlay)
                if not p.returncode and not p.stderr and result == (1, [], []):
                    clean.add(key)
            results.append((name, *result))
    return results


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--part", default="1/1", help="unit shard i/n (default all)")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    part, count = map(int, args.part.split("/"))
    if not 1 <= part <= count:
        parser.error("expected 1 <= i <= n")
    rows = list(profiles())
    check_defines(rows)
    jobs = {}
    for name, units, flags in rows:
        for unit in units:
            jobs.setdefault(unit, []).append((name, flags or census.flags_for(unit)))

    # Assign all profiles of a unit together. Balance estimated parse work
    # deterministically so independent runners partition the same list.
    shards = [[] for _ in range(count)]
    loads = [0] * count
    weights = {u: u.stat().st_size * len(v) for u, v in jobs.items()}
    for unit in sorted(jobs, key=lambda u: (-weights[u], str(u))):
        index = loads.index(min(loads))
        shards[index].append((unit, jobs[unit]))
        loads[index] += weights[unit]
    selected = shards[part - 1]
    if not selected:
        sys.exit("empty narrowing shard")
    totals = {}
    with ProcessPoolExecutor(max_workers=min(4, os.cpu_count() or 1)) as pool:
        for results in pool.map(check_unit, selected):
            for name, compiled, diags, failures in results:
                total = totals.setdefault(name, [0, [], []])
                total[0] += compiled
                total[1].extend(diags)
                total[2].extend(failures)
    status = 0
    for name, result in totals.items():
        status |= report(name, *result)
    return status


if __name__ == "__main__":
    sys.exit(main())
