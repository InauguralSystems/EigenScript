#!/usr/bin/env python3
"""Compiler-enumerated census of floating-to-integer conversions (#1763)."""
from __future__ import annotations

import argparse, json, math, os, re, shlex, subprocess, sys, tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOC = ROOT / "docs/design/float-int-census.md"
ROUND_CALL = re.compile(r"^(?:l(?:l)?rint|l(?:l)?round)[fl]?$")
INT_WORDS = re.compile(r"\b(?:char|short|int|long|_Bool|size_t|ssize_t|u?int(?:8|16|32|64)_t)\b")
RULES = {"exact-or-raise", "round-and-clamp", "truncate-after-own-test", "?"}
WERROR_FLAGS = ROOT / "tools/werror_flags.txt"
# Derived from the headers reachable through include paths added only by the
# optional extension build flags (currently FLAGS_server-db's PostgreSQL path).
OPTIONAL_EXTENSION_HEADERS = frozenset({"libpq-fe.h"})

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

def optional_sources() -> set[Path]:
    """Translation units added only by an optional server profile."""
    hosted = set(make_value("HOSTED_SOURCES").split())
    server_db = set(make_value("SERVER_DB_SOURCES").split())
    return {ROOT / name for name in server_db - hosted
            if re.fullmatch(r"src/[^/]+\.c", name)}

def include_dirs(flags: str) -> set[Path]:
    """Return the include search directories named by a Makefile flag value."""
    words = shlex.split(flags)
    dirs = set()
    i = 0
    while i < len(words):
        word = words[i]
        if word in ("-I", "-isystem") and i + 1 < len(words):
            i += 1
            dirs.add(Path(words[i]))
        elif word.startswith("-I") and len(word) > 2:
            dirs.add(Path(word[2:]))
        i += 1
    return {p if p.is_absolute() else ROOT / p for p in dirs}

def optional_extension_headers() -> dict[Path, set[str]]:
    """Derive headers supplied only by optional-extension build flags."""
    base_dirs = include_dirs(make_value("FLAGS_release"))
    extension_dirs = include_dirs(make_value("FLAGS_server-db")) - base_dirs
    if not extension_dirs:
        return {}
    result = {}
    include = re.compile(r'^\s*#\s*include\s*[<"]([^>"]+)[>"]', re.MULTILINE)
    def includes_from(source):
        pending, seen, names = [source], set(), set()
        while pending:
            path = pending.pop()
            if path in seen or not path.is_file():
                continue
            seen.add(path)
            for name in include.findall(path.read_text()):
                names.add(name)
                # Follow repository headers so an optional dependency included
                # through an extension's private header is still attributed to
                # that translation unit.
                for candidate in (path.parent / name, ROOT / "src" / name):
                    if candidate.is_file() and candidate.resolve().is_relative_to(ROOT):
                        pending.append(candidate.resolve())
                        break
        return names

    for source in optional_sources():
        supplied = includes_from(source) & OPTIONAL_EXTENSION_HEADERS
        if supplied:
            result[source] = supplied
    return result

def flags_for(path: Path) -> list[str]:
    flags = make_value("FLAGS_server-db" if path.name in {"ext_http.c","ext_net.c","ext_db.c"} else "FLAGS_release")
    # Diagnostic policy is immaterial to an AST and can reject optional TUs.
    guard_flags = set(compiler_guard_flags())
    out = [x for x in shlex.split(flags) if not x.startswith("-Werror") or x in guard_flags]
    version = (ROOT / "VERSION").read_text().strip()
    return [f'-DEIGENSCRIPT_VERSION="{version}"' if x.startswith("-DEIGENSCRIPT_VERSION=") else x for x in out]

def location(node, tu, fallback_file=None):
    loc = node.get("loc") or node.get("range", {}).get("begin", {})
    spelling = loc.get("spellingLoc")
    if "expansionLoc" in loc: loc = loc["expansionLoc"]
    file = loc.get("file", str(fallback_file or tu))
    if not os.path.isabs(file): file = str(ROOT / file)
    line = loc.get("line")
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

def declaration_file(node, tu):
    """Recover an included declaration's header when Clang elides its filename."""
    loc = node.get("loc", {})
    file = loc.get("file")
    if file:
        return Path(file)
    offset, length = loc.get("offset"), loc.get("tokLen")
    name = node.get("name", "")
    if "includedFrom" not in loc or offset is None or length is None:
        return None
    candidates = set((ROOT / "src").glob("*.h")) | set(Path(tu).parent.glob("*.h"))
    matches = []
    for header in candidates:
        data = header.read_bytes()
        if data[offset:offset + length] == name.encode():
            matches.append(header)
    return matches[0] if len(matches) == 1 else None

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

def census(srcs=None, restrict_to_src=True, run_clang=subprocess.run,
           optional_headers=None):
    found = {}
    units = 0
    skipped = []
    generated = None
    overlay_flags = []
    optional = optional_extension_headers() if optional_headers is None else optional_headers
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
            missing = re.search(r"""fatal error: ['<]?([^'<>:\n]+)[>'"]? file not found""", p.stderr)
            if missing and missing.group(1) in optional.get(tu, set()):
                skipped.append(f"{tu.relative_to(ROOT)}: optional extension header unavailable: {missing.group(1)}")
                continue
            raise RuntimeError(f"clang failed for {tu.relative_to(ROOT)}:\n{p.stderr[-4000:]}")
        units += 1
        tree = json.loads(p.stdout)
        def walk(n, function="<file>", parent=None, context_file=None):
            nonlocal found
            explicit_loc = n.get("loc", {})
            if n.get("kind") == "FunctionDecl":
                function = n.get("name", "<anonymous>")
                # Clang's JSON may elide the included header filename.  Its byte
                # offset still identifies the declaration in the original file.
                context_file = declaration_file(n, tu) or Path(explicit_loc.get("file", tu))
            kind = n.get("kind", "")
            is_cast = n.get("castKind") == "FloatingToIntegral" and not representable_constant(n)
            compute_type = n.get("computeResultType", n.get("computeLHSType", {}))
            compute_ty = compute_type.get("desugaredQualType", compute_type.get("qualType", "")).lower()
            result_type = n.get("type", {})
            result_ty = result_type.get("desugaredQualType", result_type.get("qualType", "")).lower()
            is_compound = kind == "CompoundAssignOperator" and INT_WORDS.search(result_ty) and not any(x in result_ty for x in ("float", "double")) and \
                any(word in compute_ty for word in ("float", "double"))
            called = callee(n)
            is_round = kind == "CallExpr" and bool(called and ROUND_CALL.fullmatch(called))
            if is_cast or is_compound or is_round:
                path, line, col, discriminator = location(n, tu, context_file)
                try: rel = path.resolve().relative_to(ROOT).as_posix()
                except ValueError: rel = path.resolve().as_posix()
                if line and (not restrict_to_src or re.fullmatch(r"src/[^/]+\.[ch]", rel)):
                    src_ty = "floating computation"
                    dst_ty = n.get("type",{}).get("qualType", "integer")
                    children = n.get("inner", [])
                    if is_cast and children: src_ty = children[0].get("type",{}).get("qualType", src_ty)
                    tag = "round-call" if is_round else "compound" if is_compound else "cast"
                    key = (rel, line, col, tag, discriminator)
                    found[key] = dict(file=rel, line=line, col=col, function=function,
                                      source=src_ty, destination=dst_ty, kind=tag)
            for c in n.get("inner", []): walk(c, function, n, context_file)
        walk(tree)
    if generated: generated.cleanup()
    return units, [found[k] for k in sorted(found)], skipped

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
    with tempfile.TemporaryDirectory() as d:
        p=Path(d)/"plant.c"
        base="double f(void); int g(void){return 0;}\n"
        cases=[("explicit", "double f(void); int g(void){return (int)f();}\n", 1),
               ("implicit", "double f(void); int g(void){int n=f();return n;}\n", 1),
               ("float compound", "float f(void); int g(void){int n=0;n+=f();return n;}\n", 1),
               ("typedef float compound", "typedef float real; int g(void){int n=0; real x=1.5f; n+=x; return n;}\n", 1),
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

            # The skip allowlist is derived from include paths present only in
            # the optional build flags.  Exercise the census admission path,
            # including its visible skip, without changing system headers.
            candidates = sorted(optional_sources())
            db = ROOT / "src/ext_db.c"
            allowed = optional_extension_headers()
            if allowed != {db: {"libpq-fe.h"}}:
                raise AssertionError(f"optional header derivation changed: {allowed}")
            def missing_header(name):
                return lambda *args, **kwargs: subprocess.CompletedProcess(
                    args[0], 1, "", f"fatal error: '{name}' file not found\n")
            units, got, skipped = census([db], run_clang=missing_header("libpq-fe.h"),
                                         optional_headers=allowed)
            if units or got or skipped != ["src/ext_db.c: optional extension header unavailable: libpq-fe.h"]:
                raise AssertionError(f"named optional header skip was not visible: {(units, got, skipped)}")
            print("PASS: named database header absent skips visibly")
            for candidate in candidates:
                try:
                    census([candidate], run_clang=missing_header("unrelated-missing.h"),
                           optional_headers=allowed)
                except RuntimeError as error:
                    if "unrelated-missing.h" not in str(error):
                        raise AssertionError(f"fatal error omitted header for {candidate.name}: {error}")
                else:
                    raise AssertionError(f"unrelated missing header skipped for {candidate.name}")
            print(f"PASS: unrelated missing header fatal in all {len(candidates)} optional units")
        finally: globals()["sources"],globals()["flags_for"]=old_sources,old_flags
    print("float-int-census-selftest: 14 passed")

def main():
    ap=argparse.ArgumentParser(); ap.add_argument("--check",action="store_true"); ap.add_argument("--selftest",action="store_true")
    a=ap.parse_args()
    if a.selftest: selftest(); return
    units,sites,skipped=census()
    suffix = "" if not skipped else "; SKIP: " + "; SKIP: ".join(skipped)
    print(f"units={units} sites={len(sites)}{suffix}")
    if a.check and not check_doc(sites): raise SystemExit(1)
if __name__ == "__main__": main()
