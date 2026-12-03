#!/usr/bin/env python3
"""Compiler-enumerated census of floating-to-integer conversions (#1763)."""
from __future__ import annotations

import argparse, io, json, math, os, re, shlex, subprocess, sys, tempfile
from collections import Counter
from contextlib import redirect_stdout, redirect_stderr
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOC = ROOT / "docs/design/float-int-census.md"
ROUND_CALL = re.compile(r"^(?:l(?:l)?rint|l(?:l)?round)[fl]?$")
# Canonical floating type spellings (lowercased).  C admits only arithmetic
# destinations for a compound assignment of a floating value, so a destination
# whose canonical type is not floating is integer (char, _Bool, enum, __int128,
# _BitInt, ...).  No list of integer words is kept.
FLOAT_TYPE = re.compile(r"float|double|__fp16|__bf16")
RULES = {"exact-or-raise", "round-and-clamp", "truncate-after-own-test"}
WERROR_FLAGS = ROOT / "tools/werror_flags.txt"
CORE_HELPERS = {"FLOAT_TO_INT_EXACT", "FLOAT_TO_INT_ROUND_CLAMP",
                "FLOAT_TO_INT_TRUNC_CHECKED"}

def core_helper_bodies():
    """Physical byte spans of the three replacement bodies, never call sites."""
    data = (ROOT / "src/float_int.h").read_bytes()
    lines = data.splitlines(keepends=True)
    bodies = {}
    offset = 0
    for i, line in enumerate(lines):
        match = re.match(rb"[ \t]*#[ \t]*define[ \t]+(\w+)\([^\n)]*\)", line)
        if match and match[1].decode() in CORE_HELPERS:
            name = match[1].decode()
            if name in bodies: raise RuntimeError(f"duplicate core helper: {name}")
            end = offset + len(line)
            while lines[i].rstrip(b"\r\n").endswith(b"\\"):
                i += 1
                if i == len(lines): raise RuntimeError(f"unterminated core helper: {name}")
                end += len(lines[i])
            bodies[name] = (offset + match.end(), end)
        offset += len(line)
    if bodies.keys() != CORE_HELPERS:
        raise RuntimeError(f"missing core helpers: {sorted(CORE_HELPERS - bodies.keys())}")
    return bodies

def core_helper(spelling, bodies):
    if spelling["file"] == "src/float_int.h":
        for name, (begin, end) in bodies.items():
            if begin <= spelling["offset"] < end: return name
    return None

def compiler_guard_flags() -> list[str]:
    return WERROR_FLAGS.read_text().split()

def make_value(name: str) -> str:
    p = subprocess.run(["make", "--no-print-directory", f"print-{name}"], cwd=ROOT,
                       text=True, capture_output=True)
    if p.returncode: raise RuntimeError(p.stderr.strip() or f"make print-{name} failed")
    return p.stdout.strip()

def sources() -> list[Path]:
    # The Makefile is authoritative.  Include its CLI/embedding diagnostic TUs too;
    # this is deliberately not a hand-maintained filename list.
    names = set()
    for var in ("SOURCES", "HOSTED_SOURCES", "SERVER_DB_SOURCES", "LSP_SOURCES", "DAP_SOURCES"):
        names.update(x for x in make_value(var).split() if re.fullmatch(r"src/[^/]+\.c", x))
    for p in (ROOT / "src").glob("*.c"):
        names.add(p.relative_to(ROOT).as_posix())
    return [ROOT / n for n in sorted(names)]

def flags_for(path: Path) -> list[str]:
    flags = make_value("FLAGS_server-db" if path.name in {"ext_http.c","ext_net.c","ext_db.c"} else "FLAGS_release")
    # Diagnostic policy is immaterial to an AST and can reject optional TUs.
    guard_flags = set(compiler_guard_flags())
    out = [x for x in shlex.split(flags) if not x.startswith("-Werror") or x in guard_flags]
    version = (ROOT / "VERSION").read_text().strip()
    return [f'-DEIGENSCRIPT_VERSION="{version}"' if x.startswith("-DEIGENSCRIPT_VERSION=") else x for x in out]

def location(node, tu):
    raw = node.get("loc") or node.get("range", {}).get("begin", {})
    def coordinates(loc):
        file = Path(loc.get("_file", loc.get("file", str(tu))))
        if not file.is_absolute(): file = ROOT / file
        file = file.resolve()
        try: rel = file.relative_to(ROOT).as_posix()
        except ValueError: rel = file.as_posix()
        line = loc.get("_line", loc.get("line"))
        if "offset" in loc and file.exists():
            # Macro spelling/expansion locations alternate files. Use the
            # physical offset rather than carrying a line across those files.
            line = file.read_bytes().count(b"\n", 0, loc["offset"]) + 1
        return dict(file=rel, line=line, col=loc.get("col", 0), offset=loc.get("offset", -1))
    return coordinates(raw.get("expansionLoc", raw)), coordinates(raw.get("spellingLoc", raw))

def callee(node):
    if node.get("kind") == "DeclRefExpr":
        return node.get("referencedDecl", {}).get("name")
    for child in node.get("inner", []):
        found = callee(child)
        if found:
            return found
    return None

def annotate_locations(tree, tu):
    """Give every source location its file and line.

    Clang's JSON dumper prints a location's "file" (and "line") only when it
    differs from the last location it printed, in output order.  Replaying
    that state over the dump in the same order recovers each elided value
    exactly, with no guess from file contents."""
    current_file, current_line = str(tu), None
    stack = [tree]
    while stack:
        x = stack.pop()
        if isinstance(x, dict):
            if "offset" in x:  # a bare source location
                if "file" in x: current_file = x["file"]
                if "line" in x: current_line = x["line"]
                x["_file"], x["_line"] = current_file, current_line
                continue  # its only nested object is includedFrom, not a location
            stack.extend(reversed(list(x.values())))
        elif isinstance(x, list):
            stack.extend(reversed(x))

def representable_constant(cast):
    """True only for a literal Clang has exposed and which fits the target."""
    children = cast.get("inner", [])
    if not children: return False
    n = children[0]
    while n.get("kind") in ("ParenExpr", "ImplicitCastExpr", "ConstantExpr") and n.get("inner"):
        n = n["inner"][0]
    if n.get("kind") != "FloatingLiteral": return False
    try: value = float(n["value"])
    except (KeyError, ValueError): return False
    if not math.isfinite(value) or value != math.trunc(value): return False
    ty = cast.get("type", {}).get("qualType", "")
    bits = 8 if "char" in ty else 16 if "short" in ty else 64 if "long" in ty or "64" in ty else 32
    unsigned = "unsigned" in ty or ty.startswith("u") or "size_t" in ty
    lo, hi = (0, 2**bits-1) if unsigned else (-2**(bits-1), 2**(bits-1)-1)
    return lo <= value <= hi

def census(srcs=None, restrict_to_src=True, run_clang=subprocess.run):
    found, helpers = {}, {}
    bodies = core_helper_bodies()
    units = 0
    generated = None
    overlay_flags = []
    missing_lsp = ROOT / "src/lsp_stdlib_index.h"
    if not missing_lsp.exists() and any(Path(x).name == "eigenlsp.c" for x in (srcs or sources())):
        generated = tempfile.TemporaryDirectory()
        header = Path(generated.name) / "lsp_stdlib_index.h"
        subprocess.run(["bash", "tools/gen_lsp_stdlib_index.sh", str(header)], cwd=ROOT,
                       check=True, capture_output=True, text=True)
        overlay = Path(generated.name) / "overlay.json"
        overlay.write_text(json.dumps({"version": 0, "roots": [{"type": "file",
            "name": str(missing_lsp), "external-contents": str(header)}]}))
        overlay_flags = ["-ivfsoverlay", str(overlay)]
    for tu in srcs or sources():
        cmd = [os.environ.get("CLANG", "clang"), *flags_for(tu), *overlay_flags, "-Xclang", "-ast-dump=json", "-fsyntax-only", str(tu)]
        # communicate() drains both pipes, including the pathological diagnostic plant.
        p = run_clang(cmd, cwd=ROOT, text=True, capture_output=True)
        if p.returncode:
            raise RuntimeError(f"clang failed for {tu.relative_to(ROOT)}:\n{p.stderr[-4000:]}")
        units += 1
        tree = json.loads(p.stdout)
        annotate_locations(tree, tu)
        # Typedef ids -> their type, so an alias Clang does not desugar (a
        # typedef of an anonymous enum) still resolves to its underlying type.
        aliases = {}
        stack = [tree]
        while stack:
            m = stack.pop()
            if m.get("kind") == "TypedefDecl" and "id" in m:
                aliases[m["id"]] = m.get("type", {})
            stack.extend(m.get("inner", []))
        def resolved_type(t, depth=0):
            # Follow the alias chain to the TypedefDecl's written type.  A
            # typedef of an anonymous enum is written "enum X" there, while its
            # desugaredQualType repeats the alias name.
            alias = aliases.get(t.get("typeAliasDeclId"))
            if alias is not None and depth < 32:
                return resolved_type(alias, depth + 1)
            written = t.get("qualType", "")
            if written.startswith("enum "):
                return written.lower()
            return t.get("desugaredQualType", written).lower()
        def walk(n, function="<file>", parent=None):
            nonlocal found
            if n.get("kind") == "FunctionDecl":
                function = n.get("name", "<anonymous>")
            kind = n.get("kind", "")
            is_cast = n.get("castKind") == "FloatingToIntegral" and not representable_constant(n)
            compute_type = n.get("computeResultType", n.get("computeLHSType", {}))
            compute_ty = compute_type.get("desugaredQualType", compute_type.get("qualType", "")).lower()
            result_ty = resolved_type(n.get("type", {}))
            is_compound = kind == "CompoundAssignOperator" and bool(result_ty) and \
                not FLOAT_TYPE.search(result_ty) and bool(FLOAT_TYPE.search(compute_ty))
            called = callee(n)
            is_round = kind == "CallExpr" and bool(called and ROUND_CALL.fullmatch(called))
            if is_cast or is_compound or is_round:
                expansion, spelling = location(n, tu)
                rel, line, col = expansion["file"], expansion["line"], expansion["col"]
                if line and (not restrict_to_src or re.fullmatch(r"src/[^/]+\.[ch]", rel)):
                    src_ty = "floating computation"
                    dst_ty = n.get("type",{}).get("qualType", "integer")
                    children = n.get("inner", [])
                    if is_cast and children: src_ty = children[0].get("type",{}).get("qualType", src_ty)
                    tag = "round-call" if is_round else "compound" if is_compound else "cast"
                    key = (rel, line, col, tag, spelling["file"], spelling["offset"])
                    helper = core_helper(spelling, bodies)
                    record = dict(file=rel, line=line, col=col, function=function,
                                  source=src_ty, destination=dst_ty, kind=tag,
                                  expansion=expansion, spelling=spelling)
                    if helper:
                        helpers[key] = dict(record, helper=helper)
                    else:
                        found[key] = record
            for c in n.get("inner", []): walk(c, function, n)
        walk(tree)
    if generated: generated.cleanup()
    return units, [found[k] for k in sorted(found)], [helpers[k] for k in sorted(helpers)]

def check_census(units, sites, helpers, doc=None, check=True):
    """The --check verdict, shared with compile-backed self-test plants."""
    print(f"units={units} sites={len(sites)}")
    print(f"K: {len(helpers)}")
    bodies = core_helper_bodies()
    for site in helpers:
        e, s = site["expansion"], site["spelling"]
        print(f"  {site['helper']}: expansion={e['file']}:{e['line']}:{e['col']} "
              f"spelling={s['file']}:{s['line']}:{s['col']}")
        if core_helper(s, bodies) != site["helper"]:
            print("float-int-census: FAIL: K spelling outside its core body", file=sys.stderr)
            return False
    return not check or check_doc(sites, doc or DOC)

def doc_rows(doc=DOC):
    rows=[]
    if not doc.exists(): return rows
    for line in doc.read_text().splitlines():
        if re.match(r"^\| `src/", line):
            cells=[x.strip() for x in line.strip().strip("|").split("|")]
            rows.append(cells)
    return rows

def check_doc(sites, doc=DOC):
    rows=doc_rows(doc)
    actual=Counter((s["file"],str(s["line"])) for s in sites)
    documented=Counter()
    for r in rows:
        m=re.fullmatch(r"`([^`:]+(?:/[^`:]+)*):(\d+)`", r[0])
        if m: documented[(m.group(1),m.group(2))] += 1
    if len(rows)!=len(sites) or documented!=actual:
        print(f"float-int-census: FAIL: table rows={len(rows)} sites={len(sites)} missing={list((actual-documented).elements())} stale={list((documented-actual).elements())}", file=sys.stderr)
        return False
    bad_rules = []
    for r in rows:
        rule = re.sub(r"^(?:\*\*|`)|(?:\*\*|`)$", "", r[4]) if len(r) > 4 else ""
        if rule not in RULES:
            bad_rules.append(rule or "<missing>")
    if bad_rules:
        print(f"float-int-census: FAIL: invalid RULE values={bad_rules}; allowed={sorted(RULES)}", file=sys.stderr)
        return False
    return True

def helper_selftest():
    # A scratch src/ tree keeps the production universe filter and --check
    # path intact. Only the TU/flags providers change; Clang really compiles
    # each plant, and the empty table cannot accidentally declare its sites.
    original_header = (ROOT / "src/float_int.h").read_text()
    old_root, old_doc, old_sources, old_flags = ROOT, DOC, sources, flags_for
    checked = 0
    with tempfile.TemporaryDirectory() as d:
        root = Path(d)
        (root / "src").mkdir()
        header, plant, doc = root / "src/float_int.h", root / "src/plant.c", root / "census.md"
        doc.write_text("| Site | Function | Source | Destination | RULE | Current behaviour |\n")
        include = '#include "float_int.h"\n'
        call = 'int f(double y){int out; return FLOAT_TO_INT_EXACT(y, int, &out);}\n'
        legitimate = include + '''int f(double y){
    int out;
    FLOAT_TO_INT_EXACT(y, int, &out);
    FLOAT_TO_INT_ROUND_CLAMP(y, int, &out);
    FLOAT_TO_INT_TRUNC_CHECKED(y, int, &out);
    FLOAT_TO_INT_EXACT_RANGE(y, int, 0, 10, &out);
    FLOAT_TO_INT_TRUNC_CHECKED_RANGE(y, int, 0, 10, &out);
    FLOAT_TO_INT_ROUND_CLAMP_BETWEEN(y, int, 0, 10, &out);
    return FLOAT_TO_INT_ROUND_CLAMP_RANGE(y, int, 0, 10, &out);
}
'''
        try:
            globals().update(ROOT=root, DOC=doc, sources=lambda: [plant],
                             flags_for=lambda _: compiler_guard_flags())
            def run(name, text, want_rc, want_sites, want_k, body=original_header):
                nonlocal checked
                header.write_text(body)
                plant.write_text(text)
                output = io.StringIO()
                rc = 0
                with redirect_stdout(output), redirect_stderr(output):
                    try: main(["--check"])
                    except SystemExit as error: rc = error.code
                result = output.getvalue()
                print(f"plant: {name} --check exit={rc} ({'RED' if rc else 'GREEN'})")
                print(result, end="")
                entries = [line for line in result.splitlines() if line.startswith("  FLOAT_TO_INT_")]
                if (rc != want_rc or f"units=1 sites={want_sites}\n" not in result or
                        f"K: {want_k}\n" not in result or len(entries) != want_k):
                    raise AssertionError(f"{name}: expected rc={want_rc}, sites={want_sites}, K={want_k}")
                if any("expansion=src/plant.c:" not in entry or
                       "spelling=src/float_int.h:" not in entry for entry in entries):
                    raise AssertionError(f"{name}: missing K provenance")
                if want_rc and "float-int-census: FAIL: table rows=0" not in result:
                    raise AssertionError(f"{name}: red for the wrong reason")
                checked += 1
                print(f"  PASS: {name}")
                return entries
            run("raw cast without row", "int f(double y){return (int)y;}\n", 1, 1, 0)
            baseline = run("helper calls without rows (three cores and four wrappers)",
                           legitimate, 0, 0, 7)
            run("cast in helper argument", include + call.replace("EXACT(y,", "EXACT((double)(int)y,"),
                1, 1, 1)
            # This header calls floor rather than trunc. Forward it so the
            # exact D2 trunc redefinition is exercised against the real body.
            injection = '''#include <math.h>
double g_scale;
#undef floor
#define floor(v) trunc(v)
#undef trunc
#define trunc(v) (__builtin_trunc(v) + (double)(int)g_scale)
'''
            run("D2 site macro injection", injection + include + call, 1, 1, 1)
            # Add a second cast to EXACT and shift every line. Both direct and
            # RANGE expansions grow K; no fixed K baseline is a policy here.
            needle = "            *_eigs_fe_out = (T)_eigs_fe_x;"
            if original_header.count(needle) != 1: raise AssertionError("EXACT plant anchor changed")
            edited = "/* shifted helper definitions */\n" + original_header.replace(
                needle, "            (void)(int)_eigs_fe_x; " + needle.lstrip())
            changed = run("second conversion in core body (classification stays green)",
                          legitimate, 0, 0, 9, edited)
            if changed == baseline: raise AssertionError("second core cast left K list unchanged")
            # Put the outsider at a body boundary, not far past every macro:
            # an over-wide parsed span must not absorb the next declaration.
            boundary = "#define FLOAT_TO_INT_ROUND_CLAMP(x, T, out)"
            if original_header.count(boundary) != 1: raise AssertionError("body boundary anchor changed")
            run("header conversion outside core bodies", include + call, 1, 1, 1,
                original_header.replace(boundary,
                    "static inline int outside(double x){return (int)x;}\n\n" + boundary))
        finally:
            globals().update(ROOT=old_root, DOC=old_doc, sources=old_sources, flags_for=old_flags)
    if checked != 6: raise AssertionError(f"helper plants: expected 6, checked {checked}")
    return checked

def selftest():
    with tempfile.TemporaryDirectory() as d:
        p=Path(d)/"plant.c"
        base="double f(void); int g(void){return 0;}\n"
        cases=[("explicit", "double f(void); int g(void){return (int)f();}\n", 1),
               ("implicit", "double f(void); int g(void){int n=f();return n;}\n", 1),
               ("float compound", "float f(void); int g(void){int n=0;n+=f();return n;}\n", 1),
               ("typedef float compound", "typedef float real; int g(void){int n=0; real x=1.5f; n+=x; return n;}\n", 1),
               ("enum compound", "enum Count {ZERO}; double f(void); enum Count g(void){enum Count n=ZERO;n+=f();return n;}\n", 1),
               ("typedef enum compound", "typedef enum {ZERO} Count; double f(void); Count g(void){Count n=ZERO;n+=f();return n;}\n", 1),
               ("int typedef named float compound", "typedef int float_bits; typedef float_bits fb2; double f(void); fb2 g(void){fb2 n=0;n+=f();return n;}\n", 1),
               ("typedef float destination control", "typedef float real; typedef real r2; double f(void); r2 g(void){r2 n=0;n+=f();return n;}\n", 0),
               ("_Bool compound", "double f(void); _Bool g(void){_Bool n=0;n+=f();return n;}\n", 1),
               ("typedef _Bool compound", "typedef _Bool flag; typedef flag flag2; double f(void); flag2 g(void){flag2 n=0;n+=f();return n;}\n", 1),
               ("__int128 compound", "double f(void); __int128 g(void){__int128 n=0;n+=f();return n;}\n", 1),
               ("unsigned __int128 compound", "double f(void); unsigned __int128 g(void){unsigned __int128 n=0;n+=f();return n;}\n", 1),
               ("_BitInt compound", "double f(void); _BitInt(40) g(void){_BitInt(40) n=0;n+=f();return n;}\n", 1),
               ("double destination control", "float f(void); double g(void){double n=0;n+=f();return n;}\n", 0),
               ("long double compound", "long double f(void); int g(void){int n=0;n+=f();return n;}\n", 1),
               ("representable constant control", "int g(void){return (int)1.0;}\n", 0),
               ("unrepresentable constant", "int g(void){return (int)1e100;}\n", 1),
               ("round family variants", "#include <math.h>\nlong g(float x,long double y){return lrintf(x)+lrintl(y);}\n", 2),
               ("two casts in one macro expansion", "#define TWO(x,y) ((int)(x) + (int)(y))\nint g(double x,double y){return TWO(x,y);}\n", 2)]
        # Use the same compiler invocation code and therefore the guard-required flags.
        old_sources, old_flags=sources, flags_for
        try:
            globals()["sources"]=lambda:[p]
            globals()["flags_for"]=lambda _: compiler_guard_flags()
            for name,text,want in cases:
                p.write_text(text); _, got, _=census([p], restrict_to_src=False)
                if len(got)!=want: raise AssertionError(f"{name}: wanted {want}, got {len(got)}")
                print(f"PASS: {name} plant counted")
            header=Path(d)/"plant.h"
            other=Path(d)/"other.c"
            header.write_text("static inline int planted(double x){return (int)x;}\n")
            p.write_text('#include "plant.h"\nint one(double x){return planted(x);}\n')
            other.write_text('#include "plant.h"\nint two(double x){return planted(x);}\n')
            _, got, _=census([p, other], restrict_to_src=False)
            if len(got)!=1 or got[0]["file"] != header.resolve().as_posix():
                raise AssertionError(f"header deduplication: wanted one header site, got {got}")
            print("PASS: header static-inline plant counted once across two TUs")
            # An identical header that nobody includes must not change where
            # the included header's sites are attributed (Codex finding).
            header.write_text("static inline int planted(double x){return (int)x;}\n"
                              "static inline int planted2(double x){return (int)x;}\n")
            (Path(d)/"twin.h").write_text(header.read_text())
            _, got, _=census([p, other], restrict_to_src=False)
            want_file = header.resolve().as_posix()
            if len(got)!=2 or any(g["file"] != want_file for g in got) or sorted(g["line"] for g in got) != [1, 2]:
                raise AssertionError(f"header provenance with an identical twin header: got {got}")
            print("PASS: identical unused twin header leaves header sites in the header")
            # Regression for pipe deadlock: warnings are deliberately numerous.
            p.write_text("\n".join(f"#warning diagnostic_{i}" for i in range(2000))+"\n"+base)
            globals()["flags_for"]=lambda _: ["-Wno-error=cpp", *compiler_guard_flags()]
            census([p], restrict_to_src=False); print("PASS: 2000 diagnostics drained")
            # The policy column is a closed vocabulary, independently of a
            # row's more precise description of its current behaviour.
            doc=Path(d)/"census.md"
            doc.write_text("| Site | Function | Source | Destination | RULE | current behaviour |\n"
                           "|---|---|---|---|---|---|\n"
                           "| `src/plant.c:1` | `g` | `double` | `int` | **exact-or-raise** | exact conversion |\n")
            planted=[dict(file="src/plant.c", line=1)]
            if not check_doc(planted, doc): raise AssertionError("rule vocabulary control failed")
            doc.write_text(doc.read_text().replace("exact-or-raise", "invented-rule"))
            with open(os.devnull, "w") as sink:
                old_stderr=sys.stderr
                try:
                    sys.stderr=sink
                    accepted=check_doc(planted, doc)
                finally: sys.stderr=old_stderr
            if accepted: raise AssertionError("invented RULE value was accepted")
            print("PASS: invented rule name rejected")
            # Every site now has a target rule (#1763): '?' is no longer a
            # RULE value, so a census row whose RULE is '?' fails.
            doc.write_text(doc.read_text().replace("invented-rule", "?"))
            with open(os.devnull, "w") as sink:
                old_stderr=sys.stderr
                try:
                    sys.stderr=sink
                    accepted=check_doc(planted, doc)
                finally: sys.stderr=old_stderr
            if accepted: raise AssertionError("a census row with RULE '?' was accepted")
            print("PASS: unresolved rule '?' rejected")

            # Every translation unit is mandatory in this dedicated census
            # environment.  A missing extension header must name both the unit
            # and header and fail, rather than silently reducing the census.
            db = ROOT / "src/ext_db.c"
            missing = lambda *args, **kwargs: subprocess.CompletedProcess(
                args[0], 1, "", "fatal error: 'libpq-fe.h' file not found\n")
            try:
                census([db], run_clang=missing)
            except RuntimeError as error:
                if "src/ext_db.c" not in str(error) or "libpq-fe.h" not in str(error):
                    raise AssertionError(f"fatal error omitted unit or header: {error}")
            else:
                raise AssertionError("missing database header did not fail the census")
            print("PASS: missing database header fails with unit and header named")
        finally: globals()["sources"],globals()["flags_for"]=old_sources,old_flags
    # Preserve the registry's 25 legacy checks. The additional compile plants
    # have their own exact population assertion, summary and nested PASS lines.
    helper_checked = helper_selftest()
    print(f"float-int-helper-plants: {helper_checked} passed")
    print("float-int-census-selftest: 25 passed")

def main(argv=None):
    ap=argparse.ArgumentParser(); ap.add_argument("--check",action="store_true"); ap.add_argument("--selftest",action="store_true")
    a=ap.parse_args(argv)
    if a.selftest: selftest(); return
    units,sites,helpers=census()
    if not check_census(units, sites, helpers, check=a.check): raise SystemExit(1)
if __name__ == "__main__": main()
