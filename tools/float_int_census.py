#!/usr/bin/env python3
"""Compiler-enumerated census of floating-to-integer conversions (#1763)."""
from __future__ import annotations

import argparse, json, math, os, re, shlex, subprocess, sys, tempfile
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DOC = ROOT / "docs/design/float-int-census.md"
ROUND_CALL = re.compile(r"^(?:l(?:l)?rint|l(?:l)?round)[fl]?$")
# Canonical floating type spellings (lowercased).  C admits only arithmetic
# destinations for a compound assignment of a floating value, so a destination
# whose canonical type is not floating is integer (char, _Bool, enum, __int128,
# _BitInt, ...).  No list of integer words is kept.
FLOAT_TYPE = re.compile(r"float|double|__fp16|__bf16")
RULES = {"exact-or-raise", "round-and-clamp", "truncate-after-own-test", "?"}
WERROR_FLAGS = ROOT / "tools/werror_flags.txt"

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
    found = {}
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
                path, line, col, discriminator = location(n, tu)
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
            for c in n.get("inner", []): walk(c, function, n)
        walk(tree)
    if generated: generated.cleanup()
    return units, [found[k] for k in sorted(found)]

def doc_rows(doc=DOC):
    rows=[]
    if not doc.exists(): return rows
    for line in doc.read_text().splitlines():
        if re.match(r"^\| `src/", line):
            # GFM splits a table cell on every '|' except an escaped '\|'.
            cells=[x.strip() for x in re.split(r"(?<!\\)\|", line.strip().strip("|"))]
            rows.append(cells)
    return rows

def cells_of(line):
    # GFM splits a table cell on every '|' except an escaped '\|'.
    return [x.strip() for x in re.split(r"(?<!\\)\|", line.strip().strip("|"))]

def closed_world(doc):
    """The doc's tables are a CLOSED set of line forms. This check does not
    try to read Markdown the way GitHub does (three reviews found a way to
    make GitHub show a table such a reader missed); instead every line that
    holds an unescaped '|' or an HTML table tag must be one of: the census
    header, the summary header, a delimiter row directly under its header,
    a canonical census row (6 cells) or a canonical summary row (3 cells),
    each inside its own table block. Anything else fails."""
    lines=doc.read_text().splitlines()
    main_head=re.compile(r"^\| Site \| Function \| [^|]+ \| [^|]+ \| RULE \| [^|]+ \|$")
    sum_head=re.compile(r"^\| Rule \| Sites \| [^|]+ \|$")
    delim=re.compile(r"^\|(?::?-{3,}:?\|)+$")
    main_row=re.compile(r"^\| `src/[^`|]+:\d+` \| .* \|$")
    sum_row=re.compile(r"^\| `[a-z?-]+` \| \d+ \| .* \|$")
    bad=[]; heads={"main":0, "sum":0}; block=None; expect_delim=None
    for n, l in enumerate(lines, 1):
        tabley = re.search(r"(?<!\\)\|", l) or re.search(r"<\s*/?\s*(?:table|thead|tbody|tr|td|th)\b", l, re.I)
        if expect_delim:
            if not delim.match(l) or len(cells_of(l))!=expect_delim[1]:
                bad.append((n, "header not followed by its delimiter row")); block=None
            else: block=expect_delim[0]
            expect_delim=None; continue
        if not tabley:
            # GFM continues a table onto ANY non-blank line under a row,
            # pipe or not: a table block must end in a blank line.
            if block and l.strip():
                bad.append((n, "table not ended by a blank line: " + l[:40]))
            block=None; continue
        if main_head.match(l) and len(cells_of(l))==6:
            heads["main"]+=1; expect_delim=("main", 6); continue
        if sum_head.match(l) and len(cells_of(l))==3:
            heads["sum"]+=1; expect_delim=("sum", 3); continue
        if block=="main" and main_row.match(l) and len(cells_of(l))==6: continue
        if block=="sum" and sum_row.match(l) and len(cells_of(l))==3: continue
        bad.append((n, l[:60])); block=None
    if heads!={"main":1, "sum":1}:
        bad.append((0, f"expected one census table and one rule summary, found {heads}"))
    return bad

def check_doc(sites, doc=DOC):
    bad=closed_world(doc)
    if bad:
        print(f"float-int-census: FAIL: lines outside the doc's closed table forms: {bad[:5]}", file=sys.stderr)
        return False
    rows=doc_rows(doc)
    actual=Counter((s["file"],str(s["line"])) for s in sites)
    documented=Counter()
    for r in rows:
        m=re.fullmatch(r"`([^`:]+(?:/[^`:]+)*):(\d+)`", r[0])
        if m: documented[(m.group(1),m.group(2))] += 1
    if len(rows)!=len(sites) or documented!=actual:
        print(f"float-int-census: FAIL: table rows={len(rows)} sites={len(sites)} missing={list((actual-documented).elements())} stale={list((documented-actual).elements())}", file=sys.stderr)
        return False
    # A '|' inside a cell (even inside a code span) splits the cell when
    # GitHub renders the table and drops the text after it: a row must have
    # exactly six cells.
    split=[r[0] for r in rows if len(r)!=6]
    if split:
        print(f"float-int-census: FAIL: rows with an unescaped '|' (not 6 cells): {split}", file=sys.stderr)
        return False
    bad_rules = []
    for r in rows:
        rule = re.sub(r"^(?:\*\*|`)|(?:\*\*|`)$", "", r[4]) if len(r) > 4 else ""
        if rule not in RULES:
            bad_rules.append(rule or "<missing>")
    if bad_rules:
        print(f"float-int-census: FAIL: invalid RULE values={bad_rules}; allowed={sorted(RULES)}", file=sys.stderr)
        return False
    rules=Counter(re.sub(r"^(?:\*\*|`)|(?:\*\*|`)$", "", r[4]) for r in rows)
    if rules["?"]:
        print(f"float-int-census: FAIL: {rules['?']} site(s) have no target rule (RULE '?')", file=sys.stderr)
        return False
    # The rule summary's counts are part of the record: each must equal the
    # table's count for that rule, and every rule in the table must be listed.
    # The summary is the table under the one "| Rule | Sites |" header. Every
    # row in it is read with GitHub's cell split, whatever its spacing or
    # emphasis, and a row that is not (known rule, integer, helper) fails:
    # a row the check cannot read is a row GitHub still shows.
    text=doc.read_text().splitlines()
    heads=[i for i, l in enumerate(text) if re.match(r"^\|\s*Rule\s*\|\s*Sites\s*\|", l)]
    if len(heads)!=1:
        print(f"float-int-census: FAIL: expected one rule summary table, found {len(heads)}", file=sys.stderr)
        return False
    body=[]
    for l in text[heads[0]+2:]:
        if not l.lstrip().startswith("|"): break
        body.append(l)
    pairs=[]
    for l in body:
        cells=[re.sub(r"^(?:\*\*|`)+|(?:\*\*|`)+$", "", c.strip()).strip()
               for c in re.split(r"(?<!\\)\|", l.strip().strip("|"))]
        if len(cells)!=3 or cells[0] not in RULES or not re.fullmatch(r"\d+", cells[1]):
            print(f"float-int-census: FAIL: unreadable rule summary row (need known rule | integer | helper, 3 cells): {l[:60]!r}", file=sys.stderr)
            return False
        pairs.append((cells[0], int(cells[1])))
    dup=[k for k, n in Counter(k for k, _ in pairs).items() if n > 1]
    if dup:
        print(f"float-int-census: FAIL: rule summary lists {dup} more than once", file=sys.stderr)
        return False
    summary=dict(pairs)
    want={k: v for k, v in rules.items()}
    if summary!=want:
        print(f"float-int-census: FAIL: rule summary {summary} != table {want}", file=sys.stderr)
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
                p.write_text(text); _, got=census([p], restrict_to_src=False)
                if len(got)!=want: raise AssertionError(f"{name}: wanted {want}, got {len(got)}")
                print(f"PASS: {name} plant counted")
            header=Path(d)/"plant.h"
            other=Path(d)/"other.c"
            header.write_text("static inline int planted(double x){return (int)x;}\n")
            p.write_text('#include "plant.h"\nint one(double x){return planted(x);}\n')
            other.write_text('#include "plant.h"\nint two(double x){return planted(x);}\n')
            _, got=census([p, other], restrict_to_src=False)
            if len(got)!=1 or got[0]["file"] != header.resolve().as_posix():
                raise AssertionError(f"header deduplication: wanted one header site, got {got}")
            print("PASS: header static-inline plant counted once across two TUs")
            # An identical header that nobody includes must not change where
            # the included header's sites are attributed (Codex finding).
            header.write_text("static inline int planted(double x){return (int)x;}\n"
                              "static inline int planted2(double x){return (int)x;}\n")
            (Path(d)/"twin.h").write_text(header.read_text())
            _, got=census([p, other], restrict_to_src=False)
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
                           "| `src/plant.c:1` | `g` | `double` | `int` | **exact-or-raise** | exact conversion |\n"
                           "\n| Rule | Sites | helper |\n|---|---:|---|\n| `exact-or-raise` | 1 | h |\n")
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
            def rejected(text):
                doc.write_text(text)
                with open(os.devnull, "w") as sink:
                    old_stderr=sys.stderr
                    try:
                        sys.stderr=sink
                        return not check_doc(planted, doc)
                    finally: sys.stderr=old_stderr
            row="| `src/plant.c:1` | `g` | `double` | `int` | **{}** | exact conversion |\n"
            head="| Site | Function | Source | Destination | RULE | current behaviour |\n|---|---|---|---|---|---|\n"
            summ="\n| Rule | Sites | helper |\n|---|---:|---|\n| `{}` | {} | h |\n"
            if rejected(head+row.format("exact-or-raise")+summ.format("exact-or-raise", 1)):
                raise AssertionError("summary control was rejected")
            if not rejected(head+row.format("?")+summ.format("?", 1)):
                raise AssertionError("a site with RULE '?' was accepted")
            print("PASS: unresolved rule '?' rejected")
            if not rejected(head+row.format("exact-or-raise")+summ.format("exact-or-raise", 2)):
                raise AssertionError("a wrong summary count was accepted")
            if not rejected(head+row.format("exact-or-raise")):
                raise AssertionError("a missing summary row was accepted")
            if not rejected(head+row.format("exact-or-raise")+summ.format("exact-or-raise", 2)+"| `exact-or-raise` | 1 | h |\n"):
                raise AssertionError("a stale summary row before a correct duplicate was accepted")
            print("PASS: wrong, missing or duplicated summary count rejected")
            if not rejected(head+row.format("exact-or-raise").replace("exact conversion", "keeps `|n| < 1`")+summ.format("exact-or-raise", 1)):
                raise AssertionError("a row cell split by an unescaped '|' was accepted")
            if not rejected(head+row.format("exact-or-raise")+summ.format("exact-or-raise", 1).replace("| h |", "| `|n|` h |")):
                raise AssertionError("a summary cell split by an unescaped '|' was accepted")
            if rejected(head+row.format("exact-or-raise").replace("exact conversion", "keeps `a \\|\\| b`")+summ.format("exact-or-raise", 1).replace("| h |", "| `\\|n\\|` h |")):
                raise AssertionError("a cell with an escaped '\\|' was rejected")
            print("PASS: a cell split by an unescaped '|' rejected; an escaped '\\|' accepted")
            good=head+row.format("exact-or-raise")+summ.format("exact-or-raise", 1)
            for stale in ("| `exact-or-raise` |  2 | stale |\n", "|`exact-or-raise`|2|x|\n",
                          "| **exact-or-raise** | 2 | x |\n", "| `exact_or_raise` | 2 | x |\n"):
                if not rejected(good+stale):
                    raise AssertionError(f"a non-canonical stale summary row was accepted: {stale!r}")
            if not rejected(head+row.format("exact-or-raise")+"\n| Rule | Sites | helper |\n|---|---:|---|\n|  **exact-or-raise**  |  1  | h |\n"):
                raise AssertionError("a summary row outside the canonical form was accepted")
            print("PASS: a summary row in any other spelling is rejected (canonical form only)")
            plants={
              "unwrapped row after the summary": good+"`exact-or-raise` | 99 | stale |\n",
              "second table, other header": good+"\n**Rule** | Sites\n---|---\n`exact-or-raise` | 1\n",
              "html table": good+"\n<table><tr><td>exact-or-raise</td><td>1</td></tr></table>\n",
              "delimiter replaced by a row": head+row.format("exact-or-raise")+"\n| Rule | Sites | helper |\n| `exact-or-raise` | 1 | h |\n",
              "?-row without spaces": head+row.format("exact-or-raise")+"|`src/plant.c:1`|`g`|`double`|`int`|**?**|dup|\n"+summ.format("exact-or-raise", 1),
              "?-row with a leading space": head+row.format("exact-or-raise")+" | `src/plant.c:1` | `g` | `double` | `int` | **?** | dup |\n"+summ.format("exact-or-raise", 1),
              "a second summary table": good+summ.format("exact-or-raise", 1),
              "a census row inside the summary": good.rstrip("\n")+"\n"+row.format("exact-or-raise"),
              "pipe-less line under the census": head+row.format("exact-or-raise")+"`src/plant.c:1` **?**\n"+summ.format("exact-or-raise", 1),
              "pipe-less line under the summary": good+"`?`\n",
            }
            for name, text in plants.items():
                if not rejected(text): raise AssertionError(f"closed table forms: {name} was accepted")
            if rejected(good+"\nProse with `a \\| b` in a code span.\n"):
                raise AssertionError("closed table forms: an escaped '\\|' in prose was rejected")
            print(f"PASS: closed table forms reject {len(plants)} non-canonical layouts")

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
    print("float-int-census-selftest: 29 passed")

def main():
    ap=argparse.ArgumentParser(); ap.add_argument("--check",action="store_true"); ap.add_argument("--selftest",action="store_true")
    a=ap.parse_args()
    if a.selftest: selftest(); return
    units,sites=census()
    print(f"units={units} sites={len(sites)}")
    if a.check and not check_doc(sites): raise SystemExit(1)
if __name__ == "__main__": main()
