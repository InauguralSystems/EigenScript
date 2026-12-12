#!/usr/bin/env python3
"""Compiler-enumerated census of floating-to-integer conversions (#1763)."""
from __future__ import annotations

import argparse, json, math, os, re, shlex, subprocess, sys, tempfile
from collections import Counter
from pathlib import Path
from functools import lru_cache

ROOT = Path(__file__).resolve().parent.parent
DOC = ROOT / "docs/design/float-int-census.md"
ROUND_PREFIXES = ("", "__", "__builtin_")
ROUND_FAMILIES = (r"ll?(?:rint|round)", r"u?fromfpx?")
ROUND_SUFFIXES = ("", "f", "l", "f16", "f32", "f64", "f128",
                  "f32x", "f64x", "f128x")
ROUND_CALL = re.compile(r"^(?:" + "|".join(re.escape(p) for p in ROUND_PREFIXES) +
                        r")(?:" + "|".join(ROUND_FAMILIES) + r")(?:" +
                        "|".join(re.escape(s) for s in ROUND_SUFFIXES) + r")$")
# Canonical floating type spellings (lowercased).  C admits only arithmetic
# destinations for a compound assignment of a floating value, so a destination
# whose canonical type is not floating is integer (char, _Bool, enum, __int128,
# _BitInt, ...).  No list of integer words is kept.
FLOAT_TYPE = re.compile(r"float|double|__fp16|__bf16")
RULES = {"exact-or-raise", "round-and-clamp", "truncate-after-own-test"}
WERROR_FLAGS = ROOT / "tools/werror_flags.txt"
CORE_NAMES = {f"eigs_fti_{rule}_{width}"
              for rule in ("exact", "round_clamp", "trunc_checked")
              for width in ("i64", "u64")}

def file_offset(loc, tu):
    """Physical buffer coordinates; never Clang's #line presumed coordinates."""
    loc = loc.get("expansionLoc", loc)
    file = Path(loc.get("_file", loc.get("file", str(tu))))
    if not file.is_absolute(): file = ROOT / file
    return file.resolve(), loc.get("offset", -1)

def plain_location(loc):
    # Plain file locations have no macro expansion/spelling pair.
    return "expansionLoc" not in loc and "spellingLoc" not in loc

def core_body_ranges(tree, tu):
    """Read the six named FunctionDecl's CompoundStmt ranges from this AST."""
    bodies = []
    stack = [tree]
    while stack:
        node = stack.pop()
        if node.get("kind") == "FunctionDecl" and node.get("name") in CORE_NAMES:
            for body in node.get("inner", []):
                if body.get("kind") == "CompoundStmt":
                    bounds = body.get("range", {})
                    begin, end = bounds.get("begin", {}), bounds.get("end", {})
                    if plain_location(begin) and plain_location(end):
                        first, last = file_offset(begin, tu), file_offset(end, tu)
                        if first[0] == last[0] and 0 <= first[1] <= last[1]:
                            bodies.append((node["name"], first[0], first[1], last[1]))
        stack.extend(node.get("inner", []))
    return bodies

def converted_helper(node, tu, bodies):
    # The ruling's three conjuncts. No site TU ever owns a core conversion,
    # including one that directly includes float_int.c.
    if tu.absolute() != (ROOT / "src/float_int.c").absolute(): return None
    bounds = node.get("range", {})
    begin, end = bounds.get("begin", {}), bounds.get("end", {})
    if not (plain_location(begin) and plain_location(end)): return None
    first, last = file_offset(begin, tu), file_offset(end, tu)
    for name, file, low, high in bodies:
        if first[0] == last[0] == file and low <= first[1] <= last[1] <= high:
            return name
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
    # Freestanding files are independent units too.  Derive their population
    # from Git, just as release evidence does, rather than maintaining a list.
    listed = subprocess.run(["git", "ls-files", "src/freestanding/*.c"],
                            cwd=ROOT, text=True, capture_output=True)
    if listed.returncode != 0:
        raise SystemExit("float-int-census: FAIL: git ls-files src/freestanding/*.c "
                         f"exited {listed.returncode}: {listed.stderr.strip()}")
    names.update(listed.stdout.splitlines())
    return [ROOT / n for n in sorted(names)]

def freestanding_flags(makefile: Path = ROOT / "Makefile") -> list[str]:
    """Read the compile argv of freestanding-libc-diff from the Makefile."""
    lines = makefile.read_text().splitlines()
    try: start = lines.index("freestanding-libc-diff:") + 1
    except ValueError as error: raise RuntimeError("missing freestanding-libc-diff target") from error
    recipe = []
    for line in lines[start:]:
        if not line.startswith("\t"): break
        recipe.append(line.strip().removesuffix("\\").strip())
        if not line.rstrip().endswith("\\"): break
    words = shlex.split(" ".join(recipe))
    if not words or words[0] != "$(CC)" or "-o" not in words:
        raise RuntimeError("unrecognised freestanding-libc-diff compile recipe")
    flags = words[1:words.index("-o")]
    out = []
    for flag in flags:
        out.extend(compiler_guard_flags() if flag == "$(WERROR_FLAGS)" else [flag])
    return out

def flags_for(path: Path) -> list[str]:
    if path.parent == ROOT / "src/freestanding":
        return freestanding_flags()
    flags = make_value("FLAGS_server-db" if path.name in {"ext_http.c","ext_net.c","ext_db.c"} else "FLAGS_release")
    # Diagnostic policy is immaterial to an AST and can reject optional TUs.
    guard_flags = set(compiler_guard_flags())
    out = [x for x in shlex.split(flags) if not x.startswith("-Werror") or x in guard_flags]
    version = (ROOT / "VERSION").read_text().strip()
    return [f'-DEIGENSCRIPT_VERSION="{version}"' if x.startswith("-DEIGENSCRIPT_VERSION=") else x for x in out]

def location(node, tu):
    loc = node.get("loc") or node.get("range", {}).get("begin", {})
    spelling = loc.get("spellingLoc")
    if "expansionLoc" in loc: loc = loc["expansionLoc"]
    file = loc.get("_file", loc.get("file", str(tu)))
    if not os.path.isabs(file): file = str(ROOT / file)
    line = loc.get("_line", loc.get("line"))
    if line is None and "offset" in loc and Path(file).exists():
        data = Path(file).read_bytes()
        line = data.count(b"\n", 0, loc["offset"]) + 1
    # Expansion coordinates deliberately remain the documented site.  The
    # spelling offset distinguishes multiple conversions emitted by one macro.
    discriminator = spelling.get("offset", -1) if spelling else -1
    return Path(file), line, loc.get("col", 0), discriminator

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

@lru_cache(maxsize=32)
def compiler_long_bits(tool, flags, cwd):
    """Query once per profile. The target can differ from the host (#2644)."""
    p = subprocess.run([tool, *flags, "-dM", "-E", "-x", "c", "-"], input="",
                       cwd=cwd, text=True, capture_output=True, timeout=30)
    macros = dict(re.findall(r"^#define (__SIZEOF_LONG__|__CHAR_BIT__) (\d+)$", p.stdout, re.M))
    if p.returncode or len(macros) != 2:
        raise RuntimeError(f"cannot determine sizeof(long) for {tool}: {p.stderr[-400:]}")
    return int(macros["__SIZEOF_LONG__"]) * int(macros["__CHAR_BIT__"])

def representable_constant(cast, long_bits):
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
    dest = cast.get("type", {})
    ty = dest.get("desugaredQualType", dest.get("qualType", ""))
    bits = (8 if "char" in ty else 16 if "short" in ty else
            64 if "long long" in ty or "64" in ty else long_bits if "long" in ty else 32)
    unsigned = "unsigned" in ty or ty.startswith("u") or "size_t" in ty
    lo, hi = (0, 2**bits-1) if unsigned else (-2**(bits-1), 2**(bits-1)-1)
    return lo <= value <= hi

def census(srcs=None, restrict_to_src=True, run_clang=subprocess.run, *, compile_unit=None,
           target_long_bits=None):
    found = {}
    helpers = {}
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
        if compile_unit is not None:
            if target_long_bits is None:
                raise ValueError("target compiler must supply the width of long")
            long_bits = target_long_bits
            p = compile_unit(tu)
        else:
            tool = os.environ.get("CLANG", "clang")
            flags = tuple(flags_for(tu))
            long_bits = compiler_long_bits(tool, flags, ROOT)
            cmd = [tool, *flags, *overlay_flags, "-Xclang", "-ast-dump=json", "-fsyntax-only", str(tu)]
            # communicate() drains both pipes, including the pathological diagnostic plant.
            p = run_clang(cmd, cwd=ROOT, text=True, capture_output=True)
        if p.returncode:
            try: unit = tu.relative_to(ROOT)
            except ValueError: unit = tu
            raise RuntimeError(f"clang failed for {unit}:\n{p.stderr[-4000:]}")
        units += 1
        tree = json.loads(p.stdout)
        if not isinstance(tree, dict) or tree.get("kind") != "TranslationUnitDecl" or not tree.get("inner"):
            raise RuntimeError(f"missing translation unit in AST for {tu}")
        annotate_locations(tree, tu)
        bodies = core_body_ranges(tree, tu)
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
            is_cast = n.get("castKind") == "FloatingToIntegral" and not representable_constant(n, long_bits)
            compute_type = n.get("computeResultType", n.get("computeLHSType", {}))
            compute_ty = compute_type.get("desugaredQualType", compute_type.get("qualType", "")).lower()
            result_ty = resolved_type(n.get("type", {}))
            is_compound = kind == "CompoundAssignOperator" and bool(result_ty) and \
                not FLOAT_TYPE.search(result_ty) and bool(FLOAT_TYPE.search(compute_ty))
            called = callee(n)
            is_round = kind == "CallExpr" and bool(called and ROUND_CALL.fullmatch(called))
            if is_cast or is_compound or is_round:
                path, line, col, discriminator = location(n, tu)
                try: rel = path.resolve().relative_to(ROOT).as_posix()
                except ValueError: rel = path.resolve().as_posix()
                if line and (not restrict_to_src or
                             re.fullmatch(r"src/(?:[^/]+|freestanding/[^/]+)\.[ch]", rel)):
                    src_ty = "floating computation"
                    dst_ty = n.get("type",{}).get("qualType", "integer")
                    children = n.get("inner", [])
                    if is_cast and children: src_ty = children[0].get("type",{}).get("qualType", src_ty)
                    tag = "round-call" if is_round else "compound" if is_compound else "cast"
                    key = (rel, line, col, tag, discriminator)
                    record = dict(file=rel, line=line, col=col, function=function,
                                  source=src_ty, destination=dst_ty, kind=tag)
                    helper = converted_helper(n, tu, bodies)
                    if helper:
                        helpers[key] = dict(record, helper=helper,
                                            unit=tu.relative_to(ROOT).as_posix())
                    else:
                        found[key] = record
            for c in n.get("inner", []): walk(c, function, n)
        walk(tree)
    if generated: generated.cleanup()
    return units, [found[k] for k in sorted(found)], [helpers[k] for k in sorted(helpers)]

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

def selftest():
    passed = 0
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
               ("two casts in one macro expansion", "#define TWO(x,y) ((int)(x) + (int)(y))\nint g(double x,double y){return TWO(x,y);}\n", 2)]
        # This oracle is deliberately independent of the detector constants:
        # weakening that grammar must leave a required spelling red here.
        test_prefixes = ("", "__", "__builtin_")
        test_integer_names = ("lrint", "llrint", "lround", "llround",
                              "fromfp", "ufromfp", "fromfpx", "ufromfpx")
        test_floating_names = ("rint", "round", "nearbyint", "roundeven")
        test_suffixes = ("", "f", "l", "f16", "f32", "f64", "f128",
                         "f32x", "f64x", "f128x")
        for prefix in test_prefixes:
            for family in test_integer_names:
                for suffix in test_suffixes:
                    name = prefix + family + suffix
                    result = "unsigned long" if family.startswith("u") else \
                             "long long" if family.startswith("ll") else "long"
                    # Clang reserves the traditional builtin spellings; the
                    # newer IEC 60559 suffixes are ordinary declarations on
                    # toolchains which do not yet provide those C types.
                    arg_type = {"f": "float", "l": "long double",
                                "f16": "_Float16", "f32": "float",
                                "f64": "double", "f128": "__float128",
                                "f32x": "double", "f64x": "long double",
                                "f128x": "__float128"}.get(suffix, "double")
                    args = "x,0,0" if "fromfp" in family else "x"
                    text = ("#define _GNU_SOURCE\n" + result + f" {name}({arg_type}" +
                            (",int,unsigned" if "fromfp" in family else "") +
                            f"); {result} g({arg_type} x){{return {name}({args});}}\n")
                    cases.append((f"round spelling {name}", text, 1))
        cases.append(("round family variants",
                      "#include <math.h>\nlong g(float x,long double y)"
                      "{return lrintf(x)+lrintl(y);}\n", 2))
        for prefix in test_prefixes:
            for family in test_floating_names:
                for suffix in test_suffixes:
                    name = prefix + family + suffix
                    result_type = {"f": "float", "l": "long double",
                                   "f16": "_Float16", "f32": "float",
                                   "f64": "double", "f128": "__float128",
                                   "f32x": "double", "f64x": "long double",
                                   "f128x": "__float128"}.get(suffix, "double")
                    declaration = "" if (prefix == "__builtin_" and
                                          family != "nearbyint" and suffix == "f16") \
                                  else f"{result_type} {name}({result_type}); "
                    cases.append((f"floating-result control {name}",
                                  declaration +
                                  f"{result_type} g({result_type} x)"
                                  f"{{return {name}(x);}}\n", 0))
        # #2650: the oracle lists are pinned by count and distinctness only
        # (240 spellings, 120 controls) plus the issue's three named plants, so
        # deleting a member is red here. Replacing a member with another
        # distinct name is not caught (#2650, filed).
        spellings = [c[0] for c in cases if c[0].startswith("round spelling ")]
        controls = [c[0] for c in cases if c[0].startswith("floating-result control ")]
        if len(spellings) != 3 * 8 * 10 or len(set(spellings)) != len(spellings):
            raise AssertionError(f"round spelling population: wanted 240 distinct, got {len(spellings)}")
        if len(controls) != 3 * 4 * 10 or len(set(controls)) != len(controls):
            raise AssertionError(f"floating-result control population: wanted 120 distinct, got {len(controls)}")
        for named in ("round spelling lrintf64", "round spelling fromfp",
                      "round spelling __builtin_lrint"):
            if named not in spellings:
                raise AssertionError(f"issue #2650's named plant is missing: {named}")
        print("PASS: rounding-name oracle population is 240 spellings and 120 controls")
        passed += 1
        # Use the same compiler invocation code and therefore the guard-required flags.
        old_sources, old_flags=sources, flags_for
        try:
            globals()["sources"]=lambda:[p]
            # Header-free, so the two Clang targets need no cross SDK.
            # 2^32 fits long long everywhere here, but only LP64's long.
            p.write_text("typedef unsigned long count;\n"
                         "long f(void){return (long)4294967296.0;}\n"
                         "count g(void){return (count)4294967296.0;}\n"
                         "long long h(void){return (long long)4294967296.0;}\n")
            for target, want in (("wasm32", ["f", "g"]), ("x86_64-linux-gnu", [])):
                globals()["flags_for"] = lambda _: ["-target", target, *compiler_guard_flags()]
                _, got, _ = census([p], restrict_to_src=False)
                if [s["function"] for s in got] != want:
                    raise AssertionError(f"{target} literal conversion sites: wanted {want}, got {got}")
            print("long literal sites: wasm32=2 x86_64=0")
            globals()["flags_for"]=lambda _: compiler_guard_flags()
            for name,text,want in cases:
                p.write_text(text); _, got, _=census([p], restrict_to_src=False)
                if len(got)!=want: raise AssertionError(f"{name}: wanted {want}, got {len(got)}")
                print(f"PASS: {name} plant counted")
                passed += 1
            header=Path(d)/"plant.h"
            other=Path(d)/"other.c"
            header.write_text("static inline int planted(double x){return (int)x;}\n")
            p.write_text('#include "plant.h"\nint one(double x){return planted(x);}\n')
            other.write_text('#include "plant.h"\nint two(double x){return planted(x);}\n')
            _, got, _=census([p, other], restrict_to_src=False)
            if len(got)!=1 or got[0]["file"] != header.resolve().as_posix():
                raise AssertionError(f"header deduplication: wanted one header site, got {got}")
            print("PASS: header static-inline plant counted once across two TUs")
            passed += 1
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
            passed += 1
            # Regression for pipe deadlock: warnings are deliberately numerous.
            p.write_text("\n".join(f"#warning diagnostic_{i}" for i in range(2000))+"\n"+base)
            globals()["flags_for"]=lambda _: ["-Wno-error=cpp", *compiler_guard_flags()]
            census([p], restrict_to_src=False); print("PASS: 2000 diagnostics drained")
            passed += 1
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
            passed += 1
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
            passed += 1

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
            passed += 1

            # The recipe is parsed, not duplicated: changing an argv word in a
            # temporary Makefile must change the flags observed by the tool.
            make_copy = Path(d) / "Makefile"
            make_copy.write_text((ROOT / "Makefile").read_text().replace(
                "$(CC) -O2 -fno-builtin -ffp-contract=off",
                "$(CC) -O3 -fno-builtin -ffp-contract=off", 1))
            if "-O2" not in freestanding_flags() or "-O3" not in freestanding_flags(make_copy):
                raise AssertionError("changed freestanding argv was not observed")
            print("PASS: changed freestanding-libc-diff argv observed")
            passed += 1
        finally: globals()["sources"],globals()["flags_for"]=old_sources,old_flags
    print(f"float-int-census-selftest: {passed} passed")
    from float_int_census_plants import helper_selftest
    helper_selftest(sys.modules[__name__])

def main(argv=None):
    ap=argparse.ArgumentParser(); ap.add_argument("--check",action="store_true"); ap.add_argument("--selftest",action="store_true")
    a=ap.parse_args(argv)
    if a.selftest: selftest(); return
    units,sites,helpers=census()
    print(f"units={units} sites={len(sites)}")
    print(f"K: {len(helpers)}")
    for helper in helpers:
        print(f"  {helper['helper']}: unit={helper['unit']} "
              f"location={helper['file']}:{helper['line']}:{helper['col']} "
              f"{helper['source']} -> {helper['destination']}")
    if a.check and not check_doc(sites, DOC): raise SystemExit(1)
if __name__ == "__main__": main()
