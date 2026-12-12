#!/usr/bin/env python3
# Behavioral tests for the EigenScript LSP server (src/eigenlsp).
#
# The LSP was previously only compile-checked in CI — 1200+ lines with
# zero behavioral coverage. This drives it over real JSON-RPC (the
# Content-Length framed protocol it speaks on stdin/stdout) and asserts
# the responses: initialize capabilities, didOpen/didChange diagnostics
# (the squiggle path, which was dead until the g_first_error capture
# fix), completion, hover, definition, references, and shutdown/exit.
#
# Both the release and sanitizer wrappers require the full set of checks.

import json
import subprocess
import sys
import os
import tempfile

LSP = os.environ.get("EIGENLSP", os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "src", "eigenlsp"))

# Change this in the same PR that adds or removes checks (#2314).
EXPECTED_CHECKS = 210
PASS = 0
FAIL = 0


def check(name, cond):
    global PASS, FAIL
    if cond:
        print("  PASS: " + name)
        PASS += 1
    else:
        print("  FAIL: " + name)
        FAIL += 1


def frame(obj):
    body = json.dumps(obj)
    return "Content-Length: %d\r\n\r\n%s" % (len(body), body)


# When the LSP is built with -fsanitize, ASan/UBSan/LSan write reports to the
# subprocess's stderr (NOT ours). Scan it so a sanitizer finding fails the run
# instead of being silently swallowed — this is the durable form of the manual
# probe (see test_lsp_asan.sh). Against a normal build, stderr is just [LSP]
# logs with none of these markers, so this is a no-op.
SANITIZER_MARKERS = ("AddressSanitizer", "LeakSanitizer",
                     "UndefinedBehaviorSanitizer", "runtime error:",
                     "detected memory leaks", "SUMMARY: ")
SANITIZER_HITS = []


def lsp_env():
    """Keep leaked allocations visible to LSan even after stale stack use."""
    env = os.environ.copy()
    options = env.get("LSAN_OPTIONS", "")
    if options and not options.endswith(":"):
        options += ":"
    env["LSAN_OPTIONS"] = options + "use_stacks=0:use_registers=0"
    return env


def converse(messages):
    """Feed framed messages to a fresh server, return parsed responses."""
    stream = "".join(frame(m) for m in messages)
    p = subprocess.run([LSP], input=stream, capture_output=True,
                       text=True, timeout=15, env=lsp_env())
    if p.stderr and any(mk in p.stderr for mk in SANITIZER_MARKERS):
        SANITIZER_HITS.append(p.stderr)
    if p.returncode != 0:
        raise RuntimeError("eigenlsp exited with status %d:\n%s" %
                           (p.returncode, p.stderr))
    out = p.stdout
    dec = json.JSONDecoder()
    responses = []
    i = 0
    while True:
        j = out.find('"jsonrpc"', i)
        if j < 0:
            break
        start = out.rfind("{", 0, j)
        try:
            obj, end = dec.raw_decode(out, start)
        except ValueError:
            break
        responses.append(obj)
        i = end
    return responses


def by_id(responses, rid):
    for r in responses:
        if r.get("id") == rid:
            return r
    return None


def diagnostics(responses):
    """Last publishDiagnostics array, or None."""
    d = None
    for r in responses:
        if r.get("method") == "textDocument/publishDiagnostics":
            d = r["params"]["diagnostics"]
    return d


def apply_rename(doc, result):
    """Apply a rename WorkspaceEdit's text edits to `doc` and return the
    resulting source. Validates the edit RANGES (not just newText) — the
    thing that catches a column-0 / wrong-position corruption."""
    if not isinstance(result, dict):
        return None
    edits = result.get("changes", {}).get(URI)
    if not isinstance(edits, list):
        return None
    lines = doc.split("\n")
    # Apply last-to-first so earlier edits don't shift later offsets.
    for e in sorted(edits, key=lambda e: (e["range"]["start"]["line"],
                                          e["range"]["start"]["character"]),
                    reverse=True):
        s, en = e["range"]["start"], e["range"]["end"]
        ln = s["line"]
        lines[ln] = lines[ln][:s["character"]] + e["newText"] + lines[ln][en["character"]:]
    return "\n".join(lines)


def selected_text(doc, location):
    """Return the source selected by a same-line LSP Location range."""
    if not isinstance(location, dict):
        return None
    r = location.get("range", {})
    start, end = r.get("start", {}), r.get("end", {})
    if start.get("line") != end.get("line"):
        return None
    lines = doc.splitlines()
    line = start.get("line", -1)
    if not 0 <= line < len(lines):
        return None
    return lines[line][start.get("character", 0):end.get("character", 0)]


URI = "file:///test.eigs"


def did_open(text, version=1):
    return {"jsonrpc": "2.0", "method": "textDocument/didOpen",
            "params": {"textDocument": {"uri": URI, "languageId": "eigenscript",
                                        "version": version, "text": text}}}


EIGS = os.environ.get("EIGENSCRIPT", os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "src", "eigenscript"))


def run_eigs(src):
    """Run `src` with the CLI and return (rc, stdout) — an applied rename is
    judged by what the edited program PRINTS, not only by its text."""
    p = subprocess.run([EIGS, "-e", src], capture_output=True, text=True,
                       timeout=15, stdin=subprocess.DEVNULL)
    return p.returncode, p.stdout


def rename_result(doc, rid, line, character, new_name):
    rq = {"jsonrpc": "2.0", "id": rid, "method": "textDocument/rename",
          "params": {"textDocument": {"uri": URI},
                     "position": {"line": line, "character": character},
                     "newName": new_name}}
    r = converse([INIT, did_open(doc), rq, SHUTDOWN, EXIT])
    return (by_id(r, rid) or {}).get("result")


def rename_at(doc, rid, line, character, new_name):
    return apply_rename(doc, rename_result(doc, rid, line, character, new_name))


def apply_rename_bytes(doc, result):
    """apply_rename, with ranges taken as UTF-8 BYTE offsets (the server
    advertises utf-8 positions), and refusing an out-of-bounds range —
    an edit past the end of its line is a server bug, not a no-op."""
    if not isinstance(result, dict):
        return None
    edits = result.get("changes", {}).get(URI)
    if not isinstance(edits, list):
        return None
    lines = [l.encode("utf-8") for l in doc.split("\n")]
    for e in sorted(edits, key=lambda e: (e["range"]["start"]["line"],
                                          e["range"]["start"]["character"]),
                    reverse=True):
        s, en = e["range"]["start"], e["range"]["end"]
        ln = s["line"]
        if s["line"] != en["line"] or en["character"] > len(lines[ln]):
            return None
        lines[ln] = (lines[ln][:s["character"]] + e["newText"].encode("utf-8") +
                     lines[ln][en["character"]:])
    return "\n".join(l.decode("utf-8") for l in lines)


INIT = {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}}
INIT_MULTILINE_TOKENS = {
    "jsonrpc": "2.0", "id": 1, "method": "initialize",
    "params": {"capabilities": {"textDocument": {"semanticTokens": {
        "multilineTokenSupport": True
    }}}}
}
SHUTDOWN = {"jsonrpc": "2.0", "id": 99, "method": "shutdown"}
EXIT = {"jsonrpc": "2.0", "method": "exit"}


def main():
    arming = os.environ.get("EIGENLSP_ARMING", os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "build", "release",
        "test_lsp_arming"))
    p = subprocess.run([arming], capture_output=True, text=True,
                       timeout=15, env=lsp_env())
    if any(mk in p.stderr for mk in SANITIZER_MARKERS):
        SANITIZER_HITS.append(p.stderr)
    check("bounded diagnostic arming state contract",
          p.returncode == 0 and "lsp arming: 58 passed, 0 failed" in p.stderr)
    if p.returncode != 0:
        print(p.stderr)
    print("=== LSP Behavioral Tests ===")

    # --- initialize: capabilities + serverInfo ---
    r = converse([INIT, SHUTDOWN, EXIT])
    init = by_id(r, 1)
    caps = (init or {}).get("result", {}).get("capabilities", {})
    check("initialize returns result", init is not None and "result" in init)
    check("advertises hoverProvider", caps.get("hoverProvider") is True)
    check("advertises definitionProvider", caps.get("definitionProvider") is True)
    check("advertises referencesProvider", caps.get("referencesProvider") is True)
    check("advertises completionProvider",
          isinstance(caps.get("completionProvider"), dict))
    check("advertises documentSymbolProvider", caps.get("documentSymbolProvider") is True)
    check("advertises workspaceSymbolProvider", caps.get("workspaceSymbolProvider") is True)
    check("advertises documentFormattingProvider", caps.get("documentFormattingProvider") is True)
    check("advertises renameProvider", caps.get("renameProvider") is True)
    check("advertises codeActionProvider", caps.get("codeActionProvider") is True)
    # #881: positions here are BYTE offsets, which is deliberate (the byte
    # model is a language-level promise). The defect was not SAYING so: LSP
    # 3.17 reads a server that negotiates nothing as utf-16, so a client
    # decoded byte offsets as UTF-16 code units and every range after a
    # non-ASCII character landed in the wrong place.
    check("advertises positionEncoding utf-8 (#881)",
          caps.get("positionEncoding") == "utf-8")
    stp = caps.get("semanticTokensProvider")
    check("advertises semanticTokensProvider (full)",
          isinstance(stp, dict) and stp.get("full") is True)
    legend = (stp or {}).get("legend", {}).get("tokenTypes", [])
    check("semantic legend lists function/keyword/parameter",
          all(k in legend for k in ("function", "keyword", "parameter")))
    check("serverInfo name is eigenlsp",
          (init or {}).get("result", {}).get("serverInfo", {}).get("name") == "eigenlsp")

    # --- shutdown returns null result; server exits cleanly ---
    check("shutdown returns null result",
          by_id(r, 99) is not None and by_id(r, 99).get("result") is None)

    # --- didOpen clean document → empty diagnostics ---
    r = converse([INIT, did_open("x is 5\nprint of x\n"), SHUTDOWN, EXIT])
    check("clean document → empty diagnostics", diagnostics(r) == [])

    # #1758 N4/Q6: shared tokenizer/parser/compiler accept both new spellings.
    r = converse([INIT, did_open("x is -7 // 2\nx //= 2\nprint of x\n"), SHUTDOWN, EXIT])
    check("floor division and compound assignment have clean diagnostics", diagnostics(r) == [])

    # #1366: these are capacity/stack invariants rather than observable LSP
    # semantics at today's 16-parameter parser cap. Pin the shared bound and
    # heap allocation so neither can silently regress while behavior stays green.
    lsp_source = open(os.path.join(os.path.dirname(__file__), "..", "src",
                                   "eigenlsp.c"), encoding="utf-8").read()
    check("symbol params use the parser's MAX_PARAMS bound (#1366)",
          "char params[MAX_PARAMS][64];" in lsp_source
          and "param_count && i < 16" not in lsp_source)
    check("document-symbol deduplication table is heap allocated (#1366)",
          "char (*seen)[256] = xcalloc(MAX_SYMBOLS, sizeof(*seen));" in lsp_source
          and "free(seen);" in lsp_source)

    # --- didOpen with a syntax error → one diagnostic at the right line ---
    r = converse([INIT, did_open("if x > 0\n    print of x\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("missing-colon → a diagnostic", bool(d))
    check("diagnostic at line 0 (0-based)", bool(d) and d[0]["range"]["start"]["line"] == 0)
    check("diagnostic severity is error (1)", bool(d) and d[0]["severity"] == 1)
    check("diagnostic mentions expected colon", bool(d) and "expected ':'" in d[0]["message"])

    # #1102: parser code and exact offending token survive LSP transport.
    for name in ("report", "report_value"):
        source = "define f(\n    " + name + "\n) as:\n    return 0\n"
        d = diagnostics(converse([INIT, did_open(source), SHUTDOWN, EXIT]))
        check(name + " reserved observer error code/range (#1102)",
              bool(d) and d[0].get("code") == "E005" and d[0]["severity"] == 1
              and "reserved observer form" in d[0]["message"]
              and d[0]["range"]["start"] == {"line": 1, "character": 4}
              and d[0]["range"]["end"] == {"line": 1, "character": 4 + len(name)})

    # --- unexpected character → diagnostic naming the char ---
    r = converse([INIT, did_open("x is @\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("unexpected-char → a diagnostic", bool(d))
    check("diagnostic names the character", bool(d) and "@" in d[0]["message"])

    # --- #943: depth-limit lexer diagnostics retain the stderr detail ---
    deep_fstring = "x is " + ("f\"{" * 65) + "x" + ("}\"" * 65)
    r = converse([INIT, did_open(deep_fstring), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#943 f-string depth diagnostic includes the max-level detail",
          any(x.get("message") ==
              "syntax error: f-string nesting too deep (max 64 levels)"
              for x in (d or [])))

    # The interpolation-boundary scanner runs before recursive tokenization,
    # so its own depth guard must survive hostile nesting without exhausting
    # the native stack.
    scanner_bomb = "x is " + ("f\"{" * 10000) + "x" + ("}\"" * 10000)
    r = converse([INIT, did_open(scanner_bomb), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("nested f-string boundary scan is depth-limited",
          any(x.get("message") ==
              "syntax error: f-string nesting too deep (max 64 levels)"
              for x in (d or [])))

    late_depth_doc = "x is 1\n" + deep_fstring
    r = converse([INIT, did_open(late_depth_doc), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#943 f-string depth diagnostic keeps its source line",
          any(x.get("message") ==
              "syntax error: f-string nesting too deep (max 64 levels)"
              and x.get("range", {}).get("start", {}).get("line") == 1
              for x in (d or [])))

    deep_indent = ("".join(" " * level + "if true:\n"
                           for level in range(64))
                   + " " * 64 + "x is 1\n")
    r = converse([INIT, did_open(deep_indent), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#943 indent depth diagnostic includes the max-level detail",
          any(x.get("message") ==
              "syntax error: indent too deep (max 64 levels)"
              for x in (d or [])))

    # --- #1342: a PARSE_MAX_DEPTH guard must be the recorded diagnostic ---
    # parse_block is reached by an elif chain plus nested try blocks. Indent
    # alone stops at 64, which is not enough; the chain below is.
    def lint_errors(src):
        with tempfile.NamedTemporaryFile("w", suffix=".eigs", delete=False) as tf:
            tf.write(src)
            name = tf.name
        try:
            p = subprocess.run([EIGS, "--lint", "--json", name], capture_output=True,
                               text=True, timeout=15, stdin=subprocess.DEVNULL)
        finally:
            os.unlink(name)
        try:
            got = json.loads(p.stdout)
        except ValueError:
            got = []
        return [item for item in got if item.get("severity") == "error"]

    paren_src = "x is " + "(" * 300 + "1" + ")" * 300 + "\n"
    paren_err = lint_errors(paren_src)
    check("#1342 paren nesting records expression nesting too deep",
          len(paren_err) == 1
          and paren_err[0].get("message") == "expression nesting too deep"
          and paren_err[0].get("line") == 1
          and paren_err[0].get("column") == 134)
    if not (len(paren_err) == 1 and paren_err[0].get("message") == "expression nesting too deep"):
        print("    got:", paren_err[:2])
    r = converse([INIT, did_open(paren_src), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#1342 LSP publishes expression nesting too deep, not the cascade",
          bool(d) and d[0].get("message") == "syntax error: expression nesting too deep"
          and d[0]["range"]["start"] == {"line": 0, "character": 133}
          and d[0]["range"]["end"] == {"line": 0, "character": 134})

    minus_src = "x is " + ("-" * 300) + "1\n"
    minus_err = lint_errors(minus_src)
    check("#1342 unary nesting records expression nesting too deep",
          len(minus_err) == 1
          and minus_err[0].get("message") == "expression nesting too deep"
          and minus_err[0].get("column") == 261)
    if not (len(minus_err) == 1 and minus_err[0].get("message") == "expression nesting too deep"):
        print("    got:", minus_err[:2])

    dot_src = "x is a" + (".b" * 300) + "\n"
    dot_err = lint_errors(dot_src)
    check("#1342 dot-chain records its depth error at the operator",
          len(dot_err) == 1
          and dot_err[0].get("message") == "expression too deeply nested"
          and dot_err[0].get("column") == 515)
    if not (len(dot_err) == 1 and dot_err[0].get("column") == 515):
        print("    got:", dot_err[:2])

    # Leftmost real-token error wins; synthetic f-string scaffolding yields to the lexer.
    both_src = "x is " + ("f\"{" * 65) + "x" + ("}\"" * 65)
    both_err = lint_errors(both_src + "\n")
    real_both = ("x is " + ("(" * 300) + "1" + (")" * 300) + " + "
                 + ("f\"{" * 65) + "x" + ("}\"" * 65))
    real_both_err = lint_errors(real_both + "\n")
    check("#1342 leftmost real token wins; synthetic scaffolding yields to the lexer",
          len(both_err) == 1
          and both_err[0].get("message") == "f-string nesting too deep (max 64 levels)"
          and len(real_both_err) == 1
          and real_both_err[0].get("message") == "expression nesting too deep"
          and real_both_err[0].get("column") == 134)
    if not (len(real_both_err) == 1 and real_both_err[0].get("column") == 134):
        print("    got:", real_both_err[:2])
    r = converse([INIT, did_open(both_src), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#1342 LSP yields to the lexer when the parser hit is synthetic",
          bool(d) and d[0].get("message") ==
          "syntax error: f-string nesting too deep (max 64 levels)")

    # 240 if/elif arms, then 20 nested try blocks in the last arm.
    block_lines = ["x is 1", "if x == 0:", "    y is 0"]
    for i in range(1, 240):
        block_lines += ["elif x == %d:" % i, "    y is 0"]
    block_lines.pop()

    def nest_try(ind, k):
        if k == 0:
            return [ind + "y is 2"]
        return ([ind + "try:"] + nest_try(ind + "    ", k - 1)
                + [ind + "catch e:", ind + "    y is 3"])

    block_src = "\n".join(block_lines + nest_try("    ", 20)) + "\n"
    block_err = lint_errors(block_src)
    check("#1342 block nesting records block nesting too deep",
          len(block_err) == 1
          and block_err[0].get("message") == "block nesting too deep"
          and block_err[0].get("line") == 498)
    if not (len(block_err) == 1 and block_err[0].get("message") == "block nesting too deep"):
        print("    got:", block_err[:2])
    r = converse([INIT, did_open(block_src), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#1342 LSP publishes block nesting too deep",
          bool(d) and d[0].get("message") == "syntax error: block nesting too deep"
          and d[0]["range"]["start"] == {"line": 497, "character": 72}
          and d[0]["range"]["end"] == {"line": 497, "character": 73})

    # --- error on line 3 maps to 0-based line 2 ---
    r = converse([INIT, did_open("a is 1\nb is 2\nif b\n    print of a\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("error on source line 3 → diagnostic line 2",
          bool(d) and d[0]["range"]["start"]["line"] == 2)

    # --- didChange re-runs diagnostics: error → clean clears them ---
    change_clean = {"jsonrpc": "2.0", "method": "textDocument/didChange",
                    "params": {"textDocument": {"uri": URI, "version": 2},
                               "contentChanges": [{"text": "y is 10\nprint of y\n"}]}}
    r = converse([INIT, did_open("x is @\n"), change_clean, SHUTDOWN, EXIT])
    check("didChange to valid source clears diagnostics", diagnostics(r) == [])

    # --- completion returns items ---
    comp = {"jsonrpc": "2.0", "id": 2, "method": "textDocument/completion",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 1, "character": 0}}}
    r = converse([INIT, did_open("greeting is \"hi\"\n\n"), comp, SHUTDOWN, EXIT])
    res = (by_id(r, 2) or {}).get("result", {})
    items = res.get("items") if isinstance(res, dict) else None
    check("completion returns an items list", isinstance(items, list) and len(items) > 0)
    check("completion items have labels",
          isinstance(items, list) and all("label" in it for it in items[:5]))
    check("completion surfaces a user symbol",
          isinstance(items, list) and any(it.get("label") == "greeting" for it in items))
    # #559: the list once advertised a phantom `input` builtin that was never
    # registered in the runtime — accepting the completion produced
    # `undefined variable: input` at runtime.
    check("completion does not advertise a phantom 'input' builtin",
          isinstance(items, list) and not any(it.get("label") == "input" for it in items))
    # #1102: the runtime's bytecode compatibility registry is broader than
    # the source builtin surface. Check the actual editor response, including
    # a callable control so dropping all builtins cannot pass these checks.
    check("completion still offers the callable print builtin",
          isinstance(items, list) and any(it.get("label") == "print" and
                                         it.get("kind") == 3 for it in items))
    for name in ("report", "report_value"):
        check("completion excludes reserved observer form '" + name + "'",
              isinstance(items, list) and not any(it.get("label") == name
                                                 for it in items))

    # --- #590: stdlib (lib/) completion + hover from the generated index ---
    # Completion is import-aware: the document's own `import`s scope which
    # modules' functions are offered; the detail is the rule-2 signature
    # comment, or the `define name(params) as:` shape when a module never
    # wrote one (stats has none for median; list.zip has one).
    std_doc = "import stats\nimport list\nresult is stats.stats_mean of [1, 2, 3]\n"
    comp_std = {"jsonrpc": "2.0", "id": 26, "method": "textDocument/completion",
                "params": {"textDocument": {"uri": URI}, "position": {"line": 2, "character": 12}}}
    r = converse([INIT, did_open(std_doc), comp_std, SHUTDOWN, EXIT])
    res = (by_id(r, 26) or {}).get("result", {})
    items = res.get("items") if isinstance(res, dict) and isinstance(res.get("items"), list) else []
    zip_item = next((it for it in items if it.get("label") == "zip"), None)
    check("stdlib completion offers an imported module's function (list.zip)",
          isinstance(zip_item, dict) and zip_item.get("kind") == 3)
    check("stdlib completion detail is the signature comment",
          isinstance(zip_item, dict)
          and zip_item.get("detail") == "zip of [list_a, list_b] -> list of [a, b] pairs")
    median_item = next((it for it in items if it.get("label") == "median"), None)
    check("stdlib completion falls back to the define shape (stats.median)",
          isinstance(median_item, dict)
          and median_item.get("detail") == "define median(vals) as:")
    check("stdlib completion omits unimported modules (map.map_get absent)",
          not any(it.get("label") == "map_get" for it in items))

    # --- #692: `import ` completion offers EVERY lib/ module ---
    # Asserted against the actual lib/*.eigs file set rather than a number,
    # so adding a module can never silently fall out of completion again —
    # which is exactly how the old hand-maintained array drifted 41 behind.
    lib_dir = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "lib")
    want = sorted(f[:-5] for f in os.listdir(lib_dir) if f.endswith(".eigs"))
    comp_imp = {"jsonrpc": "2.0", "id": 29, "method": "textDocument/completion",
                "params": {"textDocument": {"uri": URI},
                           "position": {"line": 0, "character": 7}}}
    r = converse([INIT, did_open("import \n"), comp_imp, SHUTDOWN, EXIT])
    res = (by_id(r, 29) or {}).get("result", {})
    items = res.get("items") if isinstance(res, dict) and isinstance(res.get("items"), list) else []
    got = sorted(it.get("label") for it in items if it.get("kind") == 9)
    missing = [m for m in want if m not in got]
    check("import completion offers every lib/ module (%d, none missing)" % len(want),
          not missing and len(want) > 0)
    if missing:
        print("    missing from completion: " + ", ".join(missing))
    # The five that a stdlib_docs-derived list would have dropped: their
    # defines are all private (ui_layout) or absent at top level
    # (text_builder), so they have no docs rows but ARE importable.
    check("import completion includes modules with no public defines",
          all(m in got for m in
              ("text_builder", "ui_dnd", "ui_focus", "ui_layout", "ui_registry")))

    # No imports in the document → no stdlib items at all.
    comp_plain = {"jsonrpc": "2.0", "id": 27, "method": "textDocument/completion",
                  "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0}}}
    r = converse([INIT, did_open("plain is 1\n"), comp_plain, SHUTDOWN, EXIT])
    res = (by_id(r, 27) or {}).get("result", {})
    items = res.get("items") if isinstance(res, dict) and isinstance(res.get("items"), list) else []
    check("stdlib completion is empty without any import",
          not any(it.get("label") in ("zip", "median", "map_get") for it in items))

    # Hover over a dotted module call shows the signature comment...
    hover_zip = {"jsonrpc": "2.0", "id": 28, "method": "textDocument/hover",
                 "params": {"textDocument": {"uri": URI}, "position": {"line": 1, "character": 11}}}
    r = converse([INIT, did_open("import list\nz is list.zip of [[1, 2], [3, 4]]\n"),
                  hover_zip, SHUTDOWN, EXIT])
    res = (by_id(r, 28) or {}).get("result")
    value = ((res or {}).get("contents") or {}).get("value", "") if isinstance(res, dict) else ""
    check("hover over an imported module's call shows the signature",
          "zip of [list_a, list_b] -> list of [a, b] pairs" in value)

    # ...and the define-shape fallback when the module wrote no comment.
    hover_mean = {"jsonrpc": "2.0", "id": 29, "method": "textDocument/hover",
                  "params": {"textDocument": {"uri": URI}, "position": {"line": 2, "character": 17}}}
    r = converse([INIT, did_open(std_doc), hover_mean, SHUTDOWN, EXIT])
    res = (by_id(r, 29) or {}).get("result")
    value = ((res or {}).get("contents") or {}).get("value", "") if isinstance(res, dict) else ""
    check("hover over a stdlib call without a signature shows the define shape",
          "define stats_mean(vals) as:" in value)

    # A function from a module the document never imported gets no hover.
    hover_noimp = {"jsonrpc": "2.0", "id": 30, "method": "textDocument/hover",
                   "params": {"textDocument": {"uri": URI}, "position": {"line": 1, "character": 7}}}
    r = converse([INIT, did_open("import stats\nz is map_get of [m, \"k\"]\n"),
                  hover_noimp, SHUTDOWN, EXIT])
    check("hover ignores a function from an unimported module",
          (by_id(r, 30) or {}).get("result") is None)

    # --- hover over a defined symbol returns contents ---
    hover = {"jsonrpc": "2.0", "id": 3, "method": "textDocument/hover",
             "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0}}}
    r = converse([INIT, did_open("myvar is 42\nprint of myvar\n"), hover, SHUTDOWN, EXIT])
    res = (by_id(r, 3) or {}).get("result")
    check("hover returns contents",
          isinstance(res, dict) and "contents" in res)
    value = ((res or {}).get("contents") or {}).get("value", "") if isinstance(res, dict) else ""
    symbol_expected = "```eigenscript\nvariable myvar — defined at line 1\n```"
    check("symbol hover is a Markdown fence with real newlines (#1998)",
          value == symbol_expected and "\\n" not in value)
    if value != symbol_expected or "\\n" in value:
        print("    decoded contents.value: %r" % value)

    # Builtins use the same Markdown response formatter as document symbols;
    # exercise both real hover sources so neither can regress independently.
    builtin_hover = {"jsonrpc": "2.0", "id": 31, "method": "textDocument/hover",
                     "params": {"textDocument": {"uri": URI},
                                "position": {"line": 0, "character": 1}}}
    r = converse([INIT, did_open("print of 1\n"), builtin_hover, SHUTDOWN, EXIT])
    res = (by_id(r, 31) or {}).get("result")
    value = ((res or {}).get("contents") or {}).get("value", "") if isinstance(res, dict) else ""
    builtin_expected = "```eigenscript\nprint — builtin; see docs/BUILTINS.md\n```"
    check("builtin hover is a Markdown fence with real newlines (#1998)",
          value == builtin_expected and "\\n" not in value)
    if value != builtin_expected or "\\n" in value:
        print("    decoded contents.value: %r" % value)

    # #1758 R1.8: the lexer already records the literal kind exactly. Hover
    # must report that kind, including integer-looking floats and decimal
    # overflow, rather than guess from a double or the displayed digits.
    numeric_literals = [
        ("0", "int"),
        ("42", "int"),
        ("9007199254740993", "int"),
        ("9223372036854775807", "int"),
        ("0xffffffffffffffff", "int"),
        ("0.0", "float"),
        ("3.0", "float"),
        ("1.5", "float"),
        ("1e3", "float"),
        (".5", "float"),
        ("9223372036854775808", "float"),
    ]
    numeric_doc = "".join("print of " + literal + "\n"
                          for literal, _ in numeric_literals)
    numeric_requests = [
        {"jsonrpc": "2.0", "id": 8000 + i, "method": "textDocument/hover",
         "params": {"textDocument": {"uri": URI},
                    "position": {"line": i, "character": 9}}}
        for i in range(len(numeric_literals))
    ]
    r = converse([INIT, did_open(numeric_doc)] + numeric_requests + [SHUTDOWN, EXIT])
    for i, (literal, kind) in enumerate(numeric_literals):
        result = (by_id(r, 8000 + i) or {}).get("result") or {}
        check("numeric literal hover: " + literal + " is " + kind,
              result.get("contents", {}).get("value") ==
              "```eigenscript\n" + kind + "\n```")

    # #2692: the first out-of-range bit is a lexer error, not an int hover.
    overflow = "0x10000000000000000"
    overflow_hover = {"jsonrpc": "2.0", "id": 8100, "method": "textDocument/hover",
                      "params": {"textDocument": {"uri": URI},
                                 "position": {"line": 0, "character": 15}}}
    r = converse([INIT, did_open("print of " + overflow + "\n"), overflow_hover, SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("oversized hex literal has an exact error span and no hover",
          bool(d) and d[0].get("code") == "E002" and overflow in d[0]["message"]
          and d[0]["range"]["start"] == {"line": 0, "character": 9}
          and d[0]["range"]["end"] == {"line": 0, "character": 9 + len(overflow)}
          and (by_id(r, 8100) or {}).get("result", "missing") is None)

    # --- definition of a used symbol returns a location ---
    define_doc = "define helper(a) as:\n    return a\nr is helper of 5\n"
    defn = {"jsonrpc": "2.0", "id": 4, "method": "textDocument/definition",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 2, "character": 5}}}
    r = converse([INIT, did_open(define_doc), defn, SHUTDOWN, EXIT])
    res = (by_id(r, 4) or {}).get("result")
    loc = res[0] if isinstance(res, list) and res else res
    helper_range = {"start": {"line": 0, "character": 7},
                    "end": {"line": 0, "character": 13}}
    check("definition range covers the function name, not `define` (#1369)",
          isinstance(loc, dict) and loc.get("range") == helper_range
          and loc.get("uri") == URI)

    # --- references returns a list ---
    refs = {"jsonrpc": "2.0", "id": 5, "method": "textDocument/references",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 7},
                       "context": {"includeDeclaration": True}}}
    r = converse([INIT, did_open(define_doc), refs, SHUTDOWN, EXIT])
    res = (by_id(r, 5) or {}).get("result")
    check("references returns a list of locations",
          isinstance(res, list) and len(res) >= 1 and "range" in res[0])
    ref_ranges = [location.get("range") for location in res] if isinstance(res, list) else []
    check("references include the function name declaration range (#1369)",
          len(ref_ranges) == 2 and helper_range in ref_ranges)

    indented_define_doc = ("define outer() as:\n"
                           "    define helper(a) as:\n"
                           "        return a\n"
                           "    return helper of 5\n")
    indented_defn = {"jsonrpc": "2.0", "id": 1369,
                     "method": "textDocument/definition",
                     "params": {"textDocument": {"uri": URI},
                                "position": {"line": 3, "character": 13}}}
    r = converse([INIT, did_open(indented_define_doc), indented_defn, SHUTDOWN, EXIT])
    loc = (by_id(r, 1369) or {}).get("result")
    loc = loc[0] if isinstance(loc, list) and loc else loc
    check("definition range includes ordinary space indentation (#1369)",
          isinstance(loc, dict) and loc.get("range") ==
              {"start": {"line": 1, "character": 11},
               "end": {"line": 1, "character": 17}})

    # Parameter declarations use parser-recorded binder positions, including
    # multiline signatures and tokens which are soft keywords in expressions.
    ordinary_doc = "define f(value) as:\n    return value\n"
    ordinary_refs = {"jsonrpc": "2.0", "id": 16140,
                     "method": "textDocument/references",
                     "params": {"textDocument": {"uri": URI},
                                "position": {"line": 1, "character": 11},
                                "context": {"includeDeclaration": True}}}
    r = converse([INIT, did_open(ordinary_doc), ordinary_refs, SHUTDOWN, EXIT])
    res = (by_id(r, 16140) or {}).get("result")
    check("ordinary parameter references select only the parameter name (#1614)",
          isinstance(res, list) and len(res) > 0
          and all(selected_text(ordinary_doc, loc) == "value" for loc in res)
          and any(loc["range"]["start"] == {"line": 0, "character": 9}
                  for loc in res))

    multiline_doc = "define f(\n    a,\n    b\n) as:\n    return a + b\n"
    multiline_refs = {"jsonrpc": "2.0", "id": 1370,
                      "method": "textDocument/references",
                      "params": {"textDocument": {"uri": URI},
                                 "position": {"line": 4, "character": 15},
                                 "context": {"includeDeclaration": True}}}
    r = converse([INIT, did_open(multiline_doc), multiline_refs, SHUTDOWN, EXIT])
    res = (by_id(r, 1370) or {}).get("result")
    check("multiline parameter references select the real declaration (#1614)",
          isinstance(res, list) and len(res) == 2
          and all(selected_text(multiline_doc, loc) == "b" for loc in res)
          and any(loc["range"]["start"] == {"line": 2, "character": 4}
                  for loc in res))

    soft_doc = "define f(at) as:\n    return at\n"
    soft_refs = {"jsonrpc": "2.0", "id": 16141,
                 "method": "textDocument/references",
                 "params": {"textDocument": {"uri": URI},
                            "position": {"line": 1, "character": 11},
                            "context": {"includeDeclaration": True}}}
    r = converse([INIT, did_open(soft_doc), soft_refs, SHUTDOWN, EXIT])
    res = (by_id(r, 16141) or {}).get("result")
    check("soft-keyword parameter references select `at` (#1614)",
          isinstance(res, list) and len(res) > 0
          and all(selected_text(soft_doc, loc) == "at" for loc in res)
          and any(loc["range"]["start"] == {"line": 0, "character": 9}
                  for loc in res))

    implicit_doc = "define bump as:\n    return n + 1\n"
    implicit_refs = {"jsonrpc": "2.0", "id": 16142,
                     "method": "textDocument/references",
                     "params": {"textDocument": {"uri": URI},
                                "position": {"line": 1, "character": 11},
                                "context": {"includeDeclaration": True}}}
    r = converse([INIT, did_open(implicit_doc), implicit_refs, SHUTDOWN, EXIT])
    res = (by_id(r, 16142) or {}).get("result")
    check("implicit parameter has references but no invented declaration (#1614)",
          isinstance(res, list) and len(res) == 1
          and selected_text(implicit_doc, res[0]) == "n"
          and res[0]["range"]["start"] == {"line": 1, "character": 11})

    default_doc = ("b is 9\n"
                   "define f(a is b, b is 2) as:\n"
                   "    return b\n")
    default_refs = {"jsonrpc": "2.0", "id": 16143,
                    "method": "textDocument/references",
                    "params": {"textDocument": {"uri": URI},
                               "position": {"line": 2, "character": 11},
                               "context": {"includeDeclaration": True}}}
    r = converse([INIT, did_open(default_doc), default_refs, SHUTDOWN, EXIT])
    res = (by_id(r, 16143) or {}).get("result")
    starts = {(loc["range"]["start"]["line"],
               loc["range"]["start"]["character"]) for loc in res} \
        if isinstance(res, list) else set()
    check("default reference is distinct from the later parameter declaration (#1614)",
          isinstance(res, list) and len(res) > 0
          and all(selected_text(default_doc, loc) == "b" for loc in res)
          and {(0, 0), (1, 14), (1, 17), (2, 11)} <= starts)

    # #1375: neither result stream may silently stop at its former fixed cap.
    many_ref_doc = "target is 1\n" + "".join("print of target\n" for _ in range(520))
    many_refs = {"jsonrpc": "2.0", "id": 5, "method": "textDocument/references",
                 "params": {"textDocument": {"uri": URI},
                            "position": {"line": 0, "character": 2},
                            "context": {"includeDeclaration": True}}}
    r = converse([INIT, did_open(many_ref_doc), many_refs, SHUTDOWN, EXIT])
    res = (by_id(r, 5) or {}).get("result")
    check("references include all 520 uses past the former 512 cap (#1375)",
          isinstance(res, list) and len(res) == 521)

    many_diag_doc = "".join("print of missing%d\n" % i for i in range(300))
    d = diagnostics(converse([INIT, did_open(many_diag_doc), SHUTDOWN, EXIT]))
    check("diagnostics include all 300 errors past the former 256 cap (#1375)",
          isinstance(d, list) and len(d) == 300)

    # --- didClose then reference on the closed doc must not crash ---
    close = {"jsonrpc": "2.0", "method": "textDocument/didClose",
             "params": {"textDocument": {"uri": URI}}}
    r = converse([INIT, did_open("z is 1\nprint of z\n"), close, SHUTDOWN, EXIT])
    check("didClose handled, shutdown still answered",
          by_id(r, 99) is not None)

    # --- documentSymbol: outline of functions + top-level vars ---
    ds_doc = "config is 1\ndefine helper(a) as:\n    return a\ndefine main() as:\n    return 0\n"
    dsym = {"jsonrpc": "2.0", "id": 6, "method": "textDocument/documentSymbol",
            "params": {"textDocument": {"uri": URI}}}
    r = converse([INIT, did_open(ds_doc), dsym, SHUTDOWN, EXIT])
    res = (by_id(r, 6) or {}).get("result")
    names = [s.get("name") for s in res] if isinstance(res, list) else []
    check("documentSymbol lists functions", "helper" in names and "main" in names)
    check("documentSymbol lists top-level var", "config" in names)
    check("documentSymbol entries have range + selectionRange",
          isinstance(res, list) and all("range" in s and "selectionRange" in s for s in res))
    check("documentSymbol function kind is 12 (Function)",
          isinstance(res, list) and any(s.get("name") == "helper" and s.get("kind") == 12 for s in res))
    helper_symbols = [s for s in res if s.get("name") == "helper"] if isinstance(res, list) else []
    check("documentSymbol function ranges cover the name (#1369)",
          len(helper_symbols) == 1
          and helper_symbols[0].get("range") == {"start": {"line": 1, "character": 7},
                                                   "end": {"line": 1, "character": 13}}
          and helper_symbols[0].get("selectionRange") == helper_symbols[0].get("range"))

    # --- workspace/symbol: case-insensitive filter across open docs ---
    wsym = {"jsonrpc": "2.0", "id": 7, "method": "workspace/symbol",
            "params": {"query": "HELP"}}
    r = converse([INIT, did_open(ds_doc), wsym, SHUTDOWN, EXIT])
    res = (by_id(r, 7) or {}).get("result")
    check("workspace/symbol filters by query (case-insensitive)",
          isinstance(res, list) and any(s.get("name") == "helper" for s in res)
          and all(s.get("name") != "main" for s in res))
    check("workspace/symbol carries a location uri+range",
          isinstance(res, list) and res and res[0].get("location", {}).get("uri") == URI
          and "range" in res[0]["location"])
    check("workspace/symbol function range covers the name (#1369)",
          isinstance(res, list) and len(res) == 1
          and res[0].get("location", {}).get("range") ==
              {"start": {"line": 1, "character": 7},
               "end": {"line": 1, "character": 13}})

    # --- formatting: whole-doc TextEdit with normalized source ---
    fmt = {"jsonrpc": "2.0", "id": 8, "method": "textDocument/formatting",
           "params": {"textDocument": {"uri": URI},
                      "options": {"tabSize": 4, "insertSpaces": True}}}
    r = converse([INIT, did_open("define f(x,y) as:\n  return x+y\n"), fmt, SHUTDOWN, EXIT])
    res = (by_id(r, 8) or {}).get("result")
    check("formatting returns a single TextEdit",
          isinstance(res, list) and len(res) == 1 and "newText" in res[0])
    check("formatting normalizes spacing",
          isinstance(res, list) and res and "x + y" in res[0]["newText"]
          and "f(x, y)" in res[0]["newText"])
    literal_doc = ('if 1:\n    if 1:\n      s is f"{ "\\\"" }"\n'
                   '      value is "start\n  a+b  \nend"\n')
    r = converse([INIT, did_open(literal_doc), fmt, SHUTDOWN, EXIT])
    literal_res = (by_id(r, 8) or {}).get("result")
    literal_want = ('if 1:\n    if 1:\n        s is f"{ "\\\"" }"\n'
                    '        value is "start\n  a+b  \nend"\n')
    check("formatting uses lexer literal and block boundaries (#1245/#1246/#1581)",
          isinstance(literal_res, list) and len(literal_res) == 1
          and literal_res[0].get("newText") == literal_want)
    cr_doc = 'value is "start\r\n\t# a+b  \r\nback\\\\\r\nslash"\r\nprint of value\r\n'
    r = converse([INIT, did_open(cr_doc), fmt, SHUTDOWN, EXIT])
    cr_res = (by_id(r, 8) or {}).get("result")
    check("formatting preserves CR bytes inside multiline literals",
          isinstance(cr_res, list) and len(cr_res) == 1
          and cr_res[0].get("newText") ==
              'value is "start\r\n\t# a+b  \r\nback\\\\\r\nslash"\nprint of value\n')
    boundary_doc = ('print of "a"+"b"\n["a","b"]\n'
                    'x is f"{y}"+"z"\nvalue is "a\nb"+x\n'
                    'values is ["a\nb",2]\n')
    boundary_want = ('print of "a" + "b"\n["a", "b"]\n'
                     'x is f"{y}" + "z"\nvalue is "a\nb" + x\n'
                     'values is ["a\nb", 2]\n')
    r = converse([INIT, did_open(boundary_doc), fmt, SHUTDOWN, EXIT])
    boundary_res = (by_id(r, 8) or {}).get("result")
    check("formatting normalizes spacing across opaque literal boundaries",
          isinstance(boundary_res, list) and len(boundary_res) == 1
          and boundary_res[0].get("newText") == boundary_want)

    # --- rename: validate the APPLIED result, not just newText. This is the
    #     regression guard for the column-0 corruption (renaming 'count' must
    #     not touch 'print', and must hit the RHS use). ---
    rename_doc = "count is 0\ncount is count + 1\nprint of count\n"
    rn = {"jsonrpc": "2.0", "id": 9, "method": "textDocument/rename",
          "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0},
                     "newName": "total"}}
    r = converse([INIT, did_open(rename_doc), rn, SHUTDOWN, EXIT])
    applied = apply_rename(rename_doc, (by_id(r, 9) or {}).get("result"))
    check("variable rename applies cleanly (all 4 occurrences, 'print' untouched)",
          applied == "total is 0\ntotal is total + 1\nprint of total\n")

    # --- function rename hits the definition and the call, nothing else ---
    fn_doc = "define helper(a) as:\n    return a + 1\nr is helper of 5\nprint of r\n"
    rnf = {"jsonrpc": "2.0", "id": 10, "method": "textDocument/rename",
           "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 7},
                      "newName": "compute"}}
    r = converse([INIT, did_open(fn_doc), rnf, SHUTDOWN, EXIT])
    applied = apply_rename(fn_doc, (by_id(r, 10) or {}).get("result"))
    check("function rename applies cleanly (def + call)",
          applied == "define compute(a) as:\n    return a + 1\nr is compute of 5\nprint of r\n")
    check("function rename preserves execution through the real CLI (#1369)",
          run_eigs(fn_doc) == (0, "6\n") and run_eigs(applied or "") == (0, "6\n"))

    # --- parameter rename works from the signature position too ---
    rnp = {"jsonrpc": "2.0", "id": 11, "method": "textDocument/rename",
           "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 14},
                      "newName": "x"}}
    r = converse([INIT, did_open(fn_doc), rnp, SHUTDOWN, EXIT])
    applied = apply_rename(fn_doc, (by_id(r, 11) or {}).get("result"))
    check("parameter rename applies cleanly from the signature",
          applied == "define helper(x) as:\n    return x + 1\nr is helper of 5\nprint of r\n")

    # --- dot-member access is a distinct binding; rename must skip it ---
    dot_doc = "count is 0\nrec is {\"count\": 5}\nv is rec.count\nprint of count\n"
    rnd = {"jsonrpc": "2.0", "id": 12, "method": "textDocument/rename",
           "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0},
                      "newName": "total"}}
    r = converse([INIT, did_open(dot_doc), rnd, SHUTDOWN, EXIT])
    applied = apply_rename(dot_doc, (by_id(r, 12) or {}).get("result"))
    check("rename skips a dot-member access (rec.count stays)",
          applied == "total is 0\nrec is {\"count\": 5}\nv is rec.count\nprint of total\n")

    # --- scope-aware: renaming a global must NOT touch a shadowing param ---
    shadow_doc = "x is 0\ndefine f(x) as:\n    return x + 1\nprint of x\n"
    rng = {"jsonrpc": "2.0", "id": 14, "method": "textDocument/rename",
           "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0},
                      "newName": "g"}}
    r = converse([INIT, did_open(shadow_doc), rng, SHUTDOWN, EXIT])
    applied = apply_rename(shadow_doc, (by_id(r, 14) or {}).get("result"))
    check("rename global skips shadowing param (def f(x) untouched)",
          applied == "g is 0\ndefine f(x) as:\n    return x + 1\nprint of g\n")

    # --- scope-aware: renaming the param must NOT touch the global ---
    rnp2 = {"jsonrpc": "2.0", "id": 15, "method": "textDocument/rename",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 1, "character": 9},
                       "newName": "p"}}
    r = converse([INIT, did_open(shadow_doc), rnp2, SHUTDOWN, EXIT])
    applied = apply_rename(shadow_doc, (by_id(r, 15) or {}).get("result"))
    check("rename param scoped to its function (global x untouched)",
          applied == "x is 0\ndefine f(p) as:\n    return p + 1\nprint of x\n")

    # --- scope-aware: implicit `n` (no-arg define) is a distinct binding ---
    # A no-param define has an implicit parameter `n`, so the body `n` is
    # NOT the global `n` (test_scope_semantics.eigs, issue #241).
    impn_doc = "n is 5\ndefine bump as:\n    n is 99\n    return n\n"
    rni = {"jsonrpc": "2.0", "id": 16, "method": "textDocument/rename",
           "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0},
                      "newName": "g"}}
    r = converse([INIT, did_open(impn_doc), rni, SHUTDOWN, EXIT])
    applied = apply_rename(impn_doc, (by_id(r, 16) or {}).get("result"))
    check("rename global n skips implicit-n body binding",
          applied == "g is 5\ndefine bump as:\n    n is 99\n    return n\n")

    # --- scope-aware: `local` is order-sensitive (binds from its decl) ---
    # The `print of x` BEFORE `local x` resolves to the outer x, so renaming
    # the local must leave that earlier read (and the globals) untouched.
    loc_doc = "x is 1\ndefine f as:\n    print of x\n    local x is 2\n    return x\nprint of x\n"
    rnl = {"jsonrpc": "2.0", "id": 17, "method": "textDocument/rename",
           "params": {"textDocument": {"uri": URI}, "position": {"line": 3, "character": 10},
                      "newName": "z"}}
    r = converse([INIT, did_open(loc_doc), rnl, SHUTDOWN, EXIT])
    applied = apply_rename(loc_doc, (by_id(r, 17) or {}).get("result"))
    check("rename local binds from decl (earlier read + globals untouched)",
          applied == "x is 1\ndefine f as:\n    print of x\n    local z is 2\n    return z\nprint of x\n")

    # ...and renaming the global from before the local hits the pre-decl read.
    rng2 = {"jsonrpc": "2.0", "id": 18, "method": "textDocument/rename",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0},
                       "newName": "z"}}
    r = converse([INIT, did_open(loc_doc), rng2, SHUTDOWN, EXIT])
    applied = apply_rename(loc_doc, (by_id(r, 18) or {}).get("result"))
    check("rename global hits pre-local read, skips the local binding",
          applied == "z is 1\ndefine f as:\n    print of z\n    local x is 2\n    return x\nprint of z\n")

    # --- scope-aware: a statement `for` creates a scope (loop var + locals) ---
    # A `local x` inside a top-level for is loop-local and does not leak
    # (test_scope_semantics.eigs SS5E/SS5F), so it is distinct from a global x.
    forloc_doc = "x is 1\nfor i in [1]:\n    local x is 2\n    print of x\nprint of x\n"
    rnfl = {"jsonrpc": "2.0", "id": 19, "method": "textDocument/rename",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 2, "character": 10},
                       "newName": "z"}}
    r = converse([INIT, did_open(forloc_doc), rnfl, SHUTDOWN, EXIT])
    applied = apply_rename(forloc_doc, (by_id(r, 19) or {}).get("result"))
    check("rename loop-local stays in the loop (globals untouched)",
          applied == "x is 1\nfor i in [1]:\n    local z is 2\n    print of z\nprint of x\n")

    # The loop variable itself is loop-scoped and does not overwrite an outer
    # same-named variable (SS8) — renaming it must not touch the global.
    iv_doc = "i is 999\nfor i in [1, 2]:\n    print of i\nprint of i\n"
    rniv = {"jsonrpc": "2.0", "id": 20, "method": "textDocument/rename",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 1, "character": 4},
                       "newName": "k"}}
    r = converse([INIT, did_open(iv_doc), rniv, SHUTDOWN, EXIT])
    applied = apply_rename(iv_doc, (by_id(r, 20) or {}).get("result"))
    check("rename loop variable scoped to the loop (outer i untouched)",
          applied == "i is 999\nfor k in [1, 2]:\n    print of k\nprint of i\n")

    # --- scope-aware: a `for`'s iterable expression is the OUTER scope ---
    # In `for i in i:` the second `i` is the outer list (evaluated before the
    # loop binds), so the loop variable and the iterable are distinct bindings.
    iter_doc = "i is [1, 2]\nfor i in i:\n    print of i\nprint of i[0]\n"
    rni1 = {"jsonrpc": "2.0", "id": 21, "method": "textDocument/rename",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 1, "character": 4},
                       "newName": "k"}}
    r = converse([INIT, did_open(iter_doc), rni1, SHUTDOWN, EXIT])
    applied = apply_rename(iter_doc, (by_id(r, 21) or {}).get("result"))
    check("rename loop var leaves the iterable expression (outer) alone",
          applied == "i is [1, 2]\nfor k in i:\n    print of k\nprint of i[0]\n")

    rni2 = {"jsonrpc": "2.0", "id": 22, "method": "textDocument/rename",
            "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0},
                       "newName": "k"}}
    r = converse([INIT, did_open(iter_doc), rni2, SHUTDOWN, EXIT])
    applied = apply_rename(iter_doc, (by_id(r, 22) or {}).get("result"))
    check("rename outer var hits the iterable expr, not the loop var/body",
          applied == "k is [1, 2]\nfor i in k:\n    print of i\nprint of k[0]\n")

    # --- scope-aware: a default-parameter expression is the OUTER scope ---
    # In `define f(b is a)`, the `a` is a default expression evaluated in the
    # outer scope — only `b` is a parameter.
    defp_doc = "a is 10\ndefine f(b is a) as:\n    return b\nprint of a\n"
    rndp1 = {"jsonrpc": "2.0", "id": 23, "method": "textDocument/rename",
             "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 0},
                        "newName": "g"}}
    r = converse([INIT, did_open(defp_doc), rndp1, SHUTDOWN, EXIT])
    applied = apply_rename(defp_doc, (by_id(r, 23) or {}).get("result"))
    check("rename global updates a default-param expression",
          applied == "g is 10\ndefine f(b is g) as:\n    return b\nprint of g\n")

    rndp2 = {"jsonrpc": "2.0", "id": 24, "method": "textDocument/rename",
             "params": {"textDocument": {"uri": URI}, "position": {"line": 1, "character": 9},
                        "newName": "q"}}
    r = converse([INIT, did_open(defp_doc), rndp2, SHUTDOWN, EXIT])
    applied = apply_rename(defp_doc, (by_id(r, 24) or {}).get("result"))
    check("rename param leaves the default expr (outer) alone",
          applied == "a is 10\ndefine f(q is a) as:\n    return q\nprint of a\n")

    # A default that references an EARLIER parameter renames with that param.
    defp2_doc = "define g(x, y is x) as:\n    return x + y\n"
    rndp3 = {"jsonrpc": "2.0", "id": 25, "method": "textDocument/rename",
             "params": {"textDocument": {"uri": URI}, "position": {"line": 0, "character": 9},
                        "newName": "p"}}
    r = converse([INIT, did_open(defp2_doc), rndp3, SHUTDOWN, EXIT])
    applied = apply_rename(defp2_doc, (by_id(r, 25) or {}).get("result"))
    check("rename param renames a default expr that references it",
          applied == "define g(p, y is p) as:\n    return p + y\n")

    # --- #1243: a lambda parameter is its own binding. Renaming the global
    # must leave a shadowing lambda's signature and body alone — renaming x to
    # `other` used to capture the lambda's second parameter and change 16 to 18.
    lam_doc = ("x is 3\nf is (x, other) => x + other\n"
               "print of (f of [7, 9])\nprint of x\n")
    applied = rename_at(lam_doc, 30, 0, 0, "other")
    check("rename global skips a shadowing lambda param (#1243)",
          applied == "other is 3\nf is (x, other) => x + other\n"
                     "print of (f of [7, 9])\nprint of other\n")
    check("renamed program prints what the original printed (#1243)",
          run_eigs(lam_doc) == (0, "16\n3\n") and
          run_eigs(applied or "") == (0, "16\n3\n"))
    # renaming the lambda parameter touches only that lambda
    sib_doc = ("x is 3\nf is (x, other) => x + other\ng is (x) => x * 2\n"
               "print of x\n")
    applied = rename_at(sib_doc, 31, 1, 6, "y")
    check("rename lambda param stays in its lambda (global, sibling untouched)",
          applied == "x is 3\nf is (y, other) => y + other\ng is (x) => x * 2\n"
                     "print of x\n")
    # nested lambdas: the outer parameter is captured by the inner body
    nest_doc = "a is 1\nk is (a) => (b) => a + b\nm is (a) => a\nprint of a\n"
    applied = rename_at(nest_doc, 32, 1, 6, "q")
    check("rename outer lambda param follows the capture into a nested lambda",
          applied == "a is 1\nk is (q) => (b) => q + b\nm is (a) => a\nprint of a\n")
    applied = rename_at(nest_doc, 33, 0, 0, "g")
    check("rename global skips nested shadowing lambdas",
          applied == "g is 1\nk is (a) => (b) => a + b\nm is (a) => a\nprint of g\n")
    # a global captured by a lambda body IS renamed; the lambda body ends at
    # the list comma, so a later same-named element is the global again
    cap_doc = ("base is 10\nadd is (v) => v + base\nv is 5\n"
               "ps is [(v) => v + base, v]\n")
    applied = rename_at(cap_doc, 34, 0, 0, "root")
    check("rename global follows captures inside lambda bodies",
          applied == "root is 10\nadd is (v) => v + root\nv is 5\n"
                     "ps is [(v) => v + root, v]\n")
    applied = rename_at(cap_doc, 35, 2, 0, "w")
    check("lambda body ends at the list comma (outer element renamed)",
          applied == "base is 10\nadd is (v) => v + base\nw is 5\n"
                     "ps is [(v) => v + base, w]\n")
    # () => ... binds the implicit n, like a no-arg define
    impl_doc = "n is 4\nz is () => n * 2\nprint of n\n"
    applied = rename_at(impl_doc, 36, 0, 0, "m")
    check("rename global n skips a zero-param lambda's implicit n",
          applied == "m is 4\nz is () => n * 2\nprint of m\n")

    # Round-2 review of #1330: the lambda recognizer must accept the parser's
    # parameter tokens (soft keywords such as `at`), and a lambda body ends
    # where the parser ends it, at a comprehension's `for`/`if`.
    sk_doc = ("x is 3\nf is (x, other, at) => x + other + at\n"
              "print of (f of [1, 2, 4])\nprint of x\n")
    applied = rename_at(sk_doc, 37, 0, 0, "other")
    check("rename global skips a lambda whose params include a soft keyword",
          applied == "other is 3\nf is (x, other, at) => x + other + at\n"
                     "print of (f of [1, 2, 4])\nprint of other\n"
          and run_eigs(sk_doc) == (0, "7\n3\n") and run_eigs(applied) == (0, "7\n3\n"))
    cf_doc = "xs is [1, 2]\nfs is [(xs) => xs * 2 for v in xs]\nprint of (len of fs)\n"
    applied = rename_at(cf_doc, 38, 0, 0, "ys")
    check("lambda body ends at a comprehension's `for` (iterable is outer)",
          applied == "ys is [1, 2]\nfs is [(xs) => xs * 2 for v in ys]\nprint of (len of fs)\n"
          and run_eigs(cf_doc) == (0, "2\n") and run_eigs(applied) == (0, "2\n"))
    # A lambda as the iterable, followed by a filter: the filter's `xs` is the
    # outer binding. (It parses; it cannot run, since iterating a function
    # raises, so this row checks the edit text only.)
    ci_doc = "xs is 1\nfs is [v for v in (xs) => [xs] if xs]\n"
    applied = rename_at(ci_doc, 39, 0, 0, "ys")
    check("lambda body ends at a comprehension's `if` (filter is outer)",
          applied == "ys is 1\nfs is [v for v in (xs) => [xs] if ys]\n")

    # --- #1244: identifiers inside an f-string interpolation keep their own
    # source span. They used to be spliced at the column after `}`, so the
    # edit landed on the closing quote and broke the program.
    fs_doc = 'count is 7\nprint of f"value={count}"\n'
    applied = apply_rename_bytes(fs_doc, rename_result(fs_doc, 40, 0, 0, "total"))
    check("rename inside an f-string interpolation edits the identifier (#1244)",
          applied == 'total is 7\nprint of f"value={total}"\n')
    check("f-string rename keeps the program's output (#1244)",
          run_eigs(fs_doc) == (0, "value=7\n") and
          run_eigs(applied or "") == (0, "value=7\n"))
    # several interpolations, surrounding text, non-ASCII literal text before
    # an identifier (UTF-8 byte positions), and a plain reference as control.
    # In the nested interpolation, count is token 65. Its source span must
    # survive growing the inner token array and splicing both expressions.
    nested = 'print of f"nested={f"{' + '1 + ' * 32 + 'count}"}"\n'
    fs2_doc = ('count is 7\nprint of f"a {count} b {count + 1} \u00e9 {count}!"\n'
               'print of ("v=" + (str of count))\n' + nested)
    applied = apply_rename_bytes(fs2_doc, rename_result(fs2_doc, 41, 0, 0, "total"))
    check("rename hits every interpolation, incl. after non-ASCII text (#1244)",
          applied == ('total is 7\nprint of f"a {total} b {total + 1} \u00e9 {total}!"\n'
                      'print of ("v=" + (str of total))\n' + nested.replace("count", "total")))
    expected = (0, "a 7 b 8 \u00e9 7!\nv=7\nnested=39\n")
    check("multi-interpolation rename keeps the output (#1244)",
          run_eigs(fs2_doc) == run_eigs(applied or "") == expected)
    # rename started FROM the interpolated occurrence resolves the same binding
    applied = apply_rename_bytes(fs_doc, rename_result(fs_doc, 42, 1, 19, "total"))
    check("rename from inside the interpolation (#1244)",
          applied == 'total is 7\nprint of f"value={total}"\n')
    # the f-string lowering's own `str` is not a source occurrence: a user
    # binding named str is renamed only where the source says str
    str_doc = 'str is 3\nprint of f"<{str}>"\n'
    applied = apply_rename_bytes(str_doc, rename_result(str_doc, 43, 0, 0, "s"))
    check("synthetic `str of` from f-string lowering is never renamed (#1244)",
          applied == 's is 3\nprint of f"<{s}>"\n')
    # #1322: a user `define str` next to an f-string. Rename edits only the
    # source's own `str` occurrences, and the f-string's output does not move
    # (its conversion never went through the user's `str`).
    dstr_doc = ('define str(x) as:\n    return "H"\n'
                'print of f"<{5}>"\nprint of (str of 5)\n')
    applied = apply_rename_bytes(dstr_doc, rename_result(dstr_doc, 44, 0, 7, "conv"))
    check("rename of a user `define str` never edits an f-string (#1322)",
          applied == ('define conv(x) as:\n    return "H"\n'
                      'print of f"<{5}>"\nprint of (conv of 5)\n')
          and run_eigs(dstr_doc) == (0, "<5>\nH\n")
          and run_eigs(applied or "") == (0, "<5>\nH\n"))

    # --- rename of a builtin/keyword is refused (null) ---
    rn_kw = {"jsonrpc": "2.0", "id": 13, "method": "textDocument/rename",
             "params": {"textDocument": {"uri": URI}, "position": {"line": 2, "character": 0},
                        "newName": "nope"}}
    r = converse([INIT, did_open(rename_doc), rn_kw, SHUTDOWN, EXIT])
    check("rename refuses a non-user symbol (print)", (by_id(r, 13) or {}).get("result") is None)

    # Adversarially many unique locals make the per-scope duplicate checks
    # quadratic.  Rename must explicitly refuse work beyond its fixed budget.
    large_locals = ("x is 0\ndefine f as:\n" +
                    "".join("    local v%d is %d\n" % (i, i) for i in range(1000)) +
                    "print of x\n")
    rnb = {"jsonrpc": "2.0", "id": 45, "method": "textDocument/rename",
           "params": {"textDocument": {"uri": URI},
                      "position": {"line": 0, "character": 0}, "newName": "y"}}
    r = converse([INIT, did_open(large_locals), rnb, SHUTDOWN, EXIT])
    budget_response = by_id(r, 45)
    check("rename refuses analysis that exceeds its work budget",
          isinstance(budget_response, dict) and
          "error" not in budget_response and
          "result" in budget_response and
          budget_response["result"] is None)

    # Name traversal is bounded too; this catches an unbudgeted strlen/strcmp
    # and verifies exhaustion is terminal across overlapping scans.
    huge_name = "v" * 250001
    huge_binding_doc = "x is 0\ndefine f(%s) as:\n    print of x\n" % huge_name
    r = converse([INIT, did_open(huge_binding_doc), rnb, SHUTDOWN, EXIT])
    huge_name_response = by_id(r, 45)
    check("rename bounds oversized binding-name traversal",
          isinstance(huge_name_response, dict) and
          "error" not in huge_name_response and
          "result" in huge_name_response and
          huge_name_response["result"] is None)

    # --- lint warnings surface as coded diagnostics (severity 2) ---
    r = converse([INIT, did_open("leftover is 5\nprint of \"hi\"\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("lint warning surfaces as a diagnostic",
          bool(d) and any(x.get("code") == "W001" for x in d))
    check("lint diagnostic severity is warning (2)",
          bool(d) and any(x.get("severity") == 2 for x in d))

    # --- E003 undefined name surfaces as an ERROR squiggle (severity 1) ---
    r = converse([INIT, did_open("x is 1\nif x > 5:\n    y is totl + 1\n    print of y\n"),
                  SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("E003 undefined name surfaces as a diagnostic",
          bool(d) and any(x.get("code") == "E003" for x in d))
    check("E003 diagnostic severity is error (1)",
          bool(d) and any(x.get("code") == "E003" and x.get("severity") == 1 for x in d))
    # #407 residual: the squiggle is token-precise — 'totl' sits at line 2
    # (0-based), chars 9..13 — not the old whole-line 0..1000 span.
    e3 = next((x for x in (d or []) if x.get("code") == "E003"), None)
    check("E003 range is token-precise (start char 9)",
          bool(e3) and e3["range"]["start"]["character"] == 9)
    check("E003 range is token-precise (end char 13)",
          bool(e3) and e3["range"]["end"]["character"] == 13)
    # #1322: the E003 near-miss never offers a reserved runtime name.
    r = converse([INIT, did_open("x is _fstr of 1\nprint of x\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    e3r = next((x for x in (d or []) if x.get("code") == "E003"), None)
    check("E003 diagnostic never suggests a reserved name (#1322)",
          bool(e3r) and "_fstr" in e3r.get("message", "")
          and "#" not in e3r.get("message", ""))

    # --- E002 parse-error range is token-precise (#407 residual) ---
    r = converse([INIT, did_open("x is 2 x is 3\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    e2 = next((x for x in (d or []) if x.get("code") == "E002"), None)
    check("E002 range starts at the offending token (char 7)",
          bool(e2) and e2["range"]["start"]["character"] == 7)
    check("E002 range ends after the token (char 8)",
          bool(e2) and e2["range"]["end"]["character"] == 8)

    r = converse([INIT, did_open("x is )\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    e2 = next((x for x in (d or []) if x.get("code") == "E002"), None)
    check("unexpected ')' range starts at its token (#1380)",
          bool(e2) and e2["range"]["start"]["character"] == 5)
    check("unexpected ')' range ends after its token (#1380)",
          bool(e2) and e2["range"]["end"]["character"] == 6)

    # --- '# lint: allow-file' silences the code in the LSP too ---
    r = converse([INIT, did_open("# lint: allow-file E003\nx is 1\nif x > 5:\n    y is totl + 1\n    print of y\n"),
                  SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("allow-file suppresses E003 in LSP diagnostics",
          not any(x.get("code") == "E003" for x in (d or [])))

    # --- unterminated f-string: publish the lexer syntax error, not E004 ---
    # The lexer parse error is recorded so the editor receives the real
    # position and message instead of a positionless compile-stage fallback.
    r = converse([INIT, did_open('x is f"abc'), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#935 unterminated f-string has no positionless E004 compile error at line 0",
          not any(x.get("code") == "E004"
                  and x.get("message") == "compile error"
                  and x.get("range", {}).get("start", {}).get("line") == 0
                  and x.get("range", {}).get("start", {}).get("character") == 0
                  for x in (d or [])))
    check("#943 unterminated f-string publishes a syntax error at line 0",
          any(x.get("severity") == 1
              and x.get("message", "").startswith("syntax error:")
              and x.get("range", {}).get("start", {}).get("line") == 0
              for x in (d or [])))

    # #943: isolate the lexer branch for an unterminated interpolation. The
    # second-line `f` starts at source column 5, so the recorder's one-byte
    # span is published at LSP line 1, characters 5..6. This exact-message
    # assertion kills the site-local mutation at src/lexer.c:424 that changes
    # only the recorded `line` argument to 0; the later generic unterminated
    # f-string recorder would otherwise replace this diagnostic.
    r = converse([INIT, did_open('\nx is f"{1'), SHUTDOWN, EXIT])
    d = diagnostics(r)
    fexpr = next((x for x in (d or []) if x.get("code") == "E002"), None)
    check("#943 unterminated f-string expression is a severity-1 E002",
          fexpr is not None and fexpr.get("severity") == 1)
    check("#943 unterminated f-string expression has the exact message",
          fexpr is not None
          and fexpr.get("message") == "syntax error: unterminated f-string expression")
    check("#943 unterminated f-string expression has the source range",
          fexpr is not None
          and fexpr.get("range") == {
              "start": {"line": 1, "character": 5},
              "end": {"line": 1, "character": 6},
          })

    # A hex NUL in an f-string points to the source backslash, even after a
    # multi-byte scalar (the server advertises UTF-8 byte positions).
    r = converse([INIT, did_open('\nx is f"é\\x00"'), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#2739 LSP reports the NUL escape at its backslash",
          any(x.get("code") == "E002" and x.get("severity") == 1
              and x.get("message") == "syntax error: a string cannot hold a NUL byte yet"
              and x.get("range", {}).get("start") == {"line": 1, "character": 9}
              for x in (d or [])))

    # --- #943: an earlier newly-recorded lexer error pre-empts a later one ---
    # This is an intentional behavior change: the line-1 `!` is the first
    # error, so it is now published instead of the line-2 unterminated string.
    r = converse([INIT, did_open('!\nx is "'), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#943 first lexer error wins over a later error",
          any(x.get("code") == "E002"
              and x.get("message") == "syntax error: expected '!=' after '!'"
              and x.get("range", {}).get("start", {}).get("line") == 0
              for x in (d or [])))

    # Lexing runs over the whole document before parsing. A lexer error on a
    # later source line must not displace a parser error on an earlier line.
    r = converse([INIT, did_open("if true\n!\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#943 earliest source error beats a later lexer error",
          any(x.get("code") == "E002"
              and "expected ':'" in x.get("message", "")
              and x.get("range", {}).get("start", {}).get("line") == 0
              for x in (d or [])))

    # #943: the first published diagnostic is earliest by source position,
    # independent of whether lexing or parsing recorded it first. Lexer
    # errors now carry their tracked source columns, so same-line candidates
    # can be compared rather than falling back to phase order.
    ordering_cases = (
        ("lexer earlier line beats parser later line", "@\nif true\n",
         "unexpected character '@'", 0, 0),
        ("parser earlier line beats lexer later line", "if true\n@\n",
         "expected ':'", 0, 7),
        ("parser earlier column beats lexer later column", "if true x @",
         "expected ':'", 0, 8),
        ("lexer earlier column beats parser later column", "if true @ x",
         "unexpected character '@'", 0, 8),
    )
    for label, source, message, line, character in ordering_cases:
        r = converse([INIT, did_open(source), SHUTDOWN, EXIT])
        d = diagnostics(r)
        check("#943 source-position ordering: " + label,
              any(x.get("code") == "E002"
                  and message in x.get("message", "")
                  and x.get("range", {}).get("start", {}).get("line") == line
                  and x.get("range", {}).get("start", {}).get("character") == character
                  for x in (d or [])))

    # --- E004: parses but does not compile → compile-stage squiggle (#935) ---
    # `break` outside a loop PARSES, so the old code published an empty
    # diagnostics array while the CLI reported the compile error.
    r = converse([INIT, did_open("break\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#935 'break' outside a loop publishes a non-empty diagnostics array",
          bool(d))
    e4 = next((x for x in (d or []) if x.get("code") == "E004"), None)
    check("#935 compile error surfaces as an E004 diagnostic", e4 is not None)
    check("#935 E004 names the compile error",
          bool(e4) and "'break' outside a loop" in e4.get("message", ""))
    check("#935 E004 severity is error (1)",
          bool(e4) and e4.get("severity") == 1)
    check("#935 E004 is on the offending line (0-based line 0)",
          bool(e4) and e4["range"]["start"]["line"] == 0)

    # --- negative: a document that compiles cleanly publishes no E004 ---
    r = converse([INIT, did_open("loop while true:\n    break\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("#935 clean compile publishes no spurious E004",
          not any(x.get("code") == "E004" for x in (d or [])))

    # Bounded temporal-query documents exercise the real JSON-RPC path;
    # test_lsp_arming.c separately witnesses arming at the compile boundary.
    temporal_doc = "x is 1\nq is what is x when 1\nprint of q\n"
    r = converse([INIT, did_open(temporal_doc), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("temporal diagnostic compile publishes diagnostics", d is not None)
    check("temporal diagnostic compile has no E004",
          d is not None and not any(x.get("code") == "E004" for x in d))
    r = converse([INIT, did_open(temporal_doc + "break\n"), SHUTDOWN, EXIT])
    d = diagnostics(r)
    check("temporal diagnostic compile retains compile errors",
          any(x.get("code") == "E004" and
              "'break' outside a loop" in x.get("message", "")
              for x in (d or [])))

    # --- codeAction offers a quickfix for the W001 diagnostic ---
    ca = {"jsonrpc": "2.0", "id": 11, "method": "textDocument/codeAction",
          "params": {"textDocument": {"uri": URI},
                     "range": {"start": {"line": 0, "character": 0},
                               "end": {"line": 0, "character": 0}},
                     "context": {"diagnostics": []}}}
    r = converse([INIT, did_open("leftover is 5\nprint of \"hi\"\n"), ca, SHUTDOWN, EXIT])
    res = (by_id(r, 11) or {}).get("result")
    check("codeAction offers a quickfix for unused variable",
          isinstance(res, list) and any(
              a.get("kind") == "quickfix" and "Remove unused variable" in a.get("title", "")
              for a in res))
    action = res[0] if isinstance(res, list) and res else None
    check("codeAction carries a WorkspaceEdit for the document",
          isinstance(action, dict) and URI in action.get("edit", {}).get("changes", {}))

    # --- codeAction on a clean line returns no fixes ---
    ca2 = dict(ca); ca2 = json.loads(json.dumps(ca)); ca2["id"] = 12
    ca2["params"]["range"] = {"start": {"line": 1, "character": 0}, "end": {"line": 1, "character": 0}}
    r = converse([INIT, did_open("leftover is 5\nprint of \"hi\"\n"), ca2, SHUTDOWN, EXIT])
    check("codeAction on a clean line is empty", (by_id(r, 12) or {}).get("result") == [])

    # --- semanticTokens: classified, delta-encoded token stream ---
    st_doc = "define add(a, b) as:\n    return a + b\nsum is add of [1, 22]\n"
    st = {"jsonrpc": "2.0", "id": 13, "method": "textDocument/semanticTokens/full",
          "params": {"textDocument": {"uri": URI}}}
    r = converse([INIT, did_open(st_doc), st, SHUTDOWN, EXIT])
    res = (by_id(r, 13) or {}).get("result")
    data = res.get("data") if isinstance(res, dict) else None
    check("semanticTokens returns data in 5-int records",
          isinstance(data, list) and len(data) > 0 and len(data) % 5 == 0)
    toks, ln, ch = [], 0, 0
    if isinstance(data, list):
        for i in range(0, len(data), 5):
            dl, dc, L, ty, _mod = data[i:i + 5]
            ln += dl
            ch = (ch + dc) if dl == 0 else dc
            toks.append((ln, ch, L, ty))
    fi = legend.index("function") if "function" in legend else 1
    ni = legend.index("number") if "number" in legend else 4
    check("semanticTokens classifies the defined function (add)",
          any(ty == fi for (_, _, _, ty) in toks))
    check("semanticTokens carries accurate lengths (22 → len 2)",
          any(ty == ni and L == 2 for (_, _, L, ty) in toks))

    # LSP clients must explicitly opt into tokens spanning line boundaries.
    # Without that capability, split a source string at every physical line.
    ml_doc = 'x is "a\nbc"\n'
    r = converse([INIT, did_open(ml_doc), st, SHUTDOWN, EXIT])
    ml_data = ((by_id(r, 13) or {}).get("result") or {}).get("data", [])
    ml_toks, ln, ch = [], 0, 0
    for i in range(0, len(ml_data), 5):
        dl, dc, length, ty, _mod = ml_data[i:i + 5]
        ln += dl
        ch = (ch + dc) if dl == 0 else dc
        ml_toks.append((ln, ch, length, ty))
    si = legend.index("string") if "string" in legend else 5
    check("semanticTokens split a multi-line string for default clients (#1380)",
          (0, 5, 2, si) in ml_toks and (1, 0, 3, si) in ml_toks)

    r = converse([INIT_MULTILINE_TOKENS, did_open(ml_doc), st, SHUTDOWN, EXIT])
    ml_data = ((by_id(r, 13) or {}).get("result") or {}).get("data", [])
    ml_toks, ln, ch = [], 0, 0
    for i in range(0, len(ml_data), 5):
        dl, dc, length, ty, _mod = ml_data[i:i + 5]
        ln += dl
        ch = (ch + dc) if dl == 0 else dc
        ml_toks.append((ln, ch, length, ty))
    check("semanticTokens preserve a multi-line token for opted-in clients (#1380)",
          (0, 5, 6, si) in ml_toks and not any(t[0] == 1 and t[3] == si for t in ml_toks))

    # #1244: f-string lowering tokens are flagged synthetic and skipped, so
    # the stream stays in source order and the interpolated identifier sits
    # at its real column.
    fst = {"jsonrpc": "2.0", "id": 44, "method": "textDocument/semanticTokens/full",
           "params": {"textDocument": {"uri": URI}}}
    r = converse([INIT, did_open('count is 7\nprint of f"value={count}"\n'), fst,
                  SHUTDOWN, EXIT])
    fres = (by_id(r, 44) or {}).get("result")
    fdata = fres.get("data") if isinstance(fres, dict) else []
    ftoks, ln, ch = [], 0, 0
    for i in range(0, len(fdata or []), 5):
        dl, dc, L, ty, _mod = fdata[i:i + 5]
        ln += dl
        ch = (ch + dc) if dl == 0 else dc
        ftoks.append((ln, ch, L))
    check("semanticTokens place an interpolated name at its source span (#1244)",
          (1, 18, 5) in ftoks and
          all(a[0] < b[0] or (a[0] == b[0] and a[1] + a[2] <= b[1])
              for a, b in zip(ftoks, ftoks[1:])))

    # #1244: a parse error ON a synthesized token (the `)` closing the lowered
    # interpolation) still reports a real source column in `--lint --json`,
    # not column 1; the depth-limit lexer error is not displaced by the parse
    # errors it causes on the same line.
    for src, want_col, label in (
            ('x is 1\ny is f"{[x}"\n', 12, "unclosed list"),
            ('x is 1\ny is f"{x.}"\n', 12, "dangling dot"),
            (deep_fstring + "\n", None, "depth limit")):
        with tempfile.NamedTemporaryFile("w", suffix=".eigs", delete=False) as tf:
            tf.write(src)
        try:
            p = subprocess.run([EIGS, "--lint", "--json", tf.name], capture_output=True,
                               text=True, timeout=15, stdin=subprocess.DEVNULL)
        finally:
            os.unlink(tf.name)
        try:
            ds = json.loads(p.stdout)
        except ValueError:
            ds = []
        e = [d for d in ds if d.get("severity") == "error"]
        if want_col is None:
            ok = (len(e) == 1 and e[0].get("line") == 1 and
                  e[0].get("message") == "f-string nesting too deep (max 64 levels)")
        else:
            ok = len(e) == 1 and e[0].get("line") == 2 and e[0].get("column") == want_col
        check(f"--lint --json error on a synthesized token keeps its column: {label} (#1244)",
              ok)
        if not ok:
            print("    got:", p.stdout[:300])

    # --- #1343: a token's column is a BYTE offset, tabs included. The lexer
    # counted a leading tab as 4 columns in token spans (right for indentation
    # width, wrong for positions), so every token after a leading tab sat 3
    # bytes right per tab and a rename rewrote the wrong bytes.
    tab_doc = ("count is 7\nif count > 0:\n\tprint of count\n"
               "\tcount is count + 1\nprint of count\n")
    applied = apply_rename_bytes(tab_doc, rename_result(tab_doc, 1343, 0, 0, "total"))
    check("rename on a TAB-indented line edits the identifier (#1343)",
          applied == ("total is 7\nif total > 0:\n\tprint of total\n"
                      "\ttotal is total + 1\nprint of total\n"))
    check("TAB-indented rename keeps the program's output (#1343)",
          run_eigs(tab_doc) == (0, "7\n8\n") and
          run_eigs(applied or "") == (0, "7\n8\n"))
    # a leading tab inside an interpolation: the brace text is sub-lexed from
    # line start, which took the same 4-per-tab path (#1331 extended it here)
    ftab_doc = 'count is 7\nprint of f"n={\tcount}"\n'
    applied = apply_rename_bytes(ftab_doc, rename_result(ftab_doc, 1344, 0, 0, "total"))
    check("rename after a leading tab inside f\"{...}\" (#1343)",
          applied == 'total is 7\nprint of f"n={\ttotal}"\n')
    check("f-string TAB rename keeps the program's output (#1343)",
          run_eigs(ftab_doc) == (0, "n=7\n") and
          run_eigs(applied or "") == (0, "n=7\n"))
    # semantic tokens on a tab-indented line: `a` in "\treturn a + 1" is byte 8
    stt = {"jsonrpc": "2.0", "id": 1345, "method": "textDocument/semanticTokens/full",
           "params": {"textDocument": {"uri": URI}}}
    r = converse([INIT, did_open("define f(a) as:\n\treturn a + 1\nprint of (f of 2)\n"),
                  stt, SHUTDOWN, EXIT])
    tres = (by_id(r, 1345) or {}).get("result")
    tdata = tres.get("data") if isinstance(tres, dict) else []
    ttoks, ln, ch = [], 0, 0
    for i in range(0, len(tdata or []), 5):
        dl, dc, L, ty, _mod = tdata[i:i + 5]
        ln += dl
        ch = (ch + dc) if dl == 0 else dc
        ttoks.append((ln, ch, L))
    check("semanticTokens on a TAB-indented line use byte columns (#1343)",
          (1, 1, 6) in ttoks and (1, 8, 1) in ttoks and (1, 12, 1) in ttoks)
    # cursor lookup: definition requested ON `helper` (byte 6 of "\tr is helper of 5")
    tdef_doc = "define helper(a) as:\n    return a\nif 1 > 0:\n\tr is helper of 5\n"
    tdefn = {"jsonrpc": "2.0", "id": 1346, "method": "textDocument/definition",
             "params": {"textDocument": {"uri": URI},
                        "position": {"line": 3, "character": 6}}}
    # control: byte 3 is `is`, a keyword with no definition. The old 4-per-tab
    # columns put `is` at 6, so the request above resolved to nothing.
    tdefc = {"jsonrpc": "2.0", "id": 1347, "method": "textDocument/definition",
             "params": {"textDocument": {"uri": URI},
                        "position": {"line": 3, "character": 3}}}
    r = converse([INIT, did_open(tdef_doc), tdefn, tdefc, SHUTDOWN, EXIT])
    res = (by_id(r, 1346) or {}).get("result")
    loc = res[0] if isinstance(res, list) and res else res
    check("definition at a position on a TAB-indented line finds the token (#1343)",
          isinstance(loc, dict) and loc.get("range", {}).get("start", {}).get("line") == 0
          and by_id(r, 1347) is not None and by_id(r, 1347).get("result") is None)
    # diagnostics: a lexer error and a lint (E003) error on tab-indented lines
    d = diagnostics(converse([INIT, did_open("if 1 > 0:\n\tx is @\n"), SHUTDOWN, EXIT]))
    check("LSP parse diagnostic on a TAB-indented line is at the byte column (#1343)",
          bool(d) and d[0]["range"]["start"] == {"line": 1, "character": 6})
    d = diagnostics(converse([INIT, did_open("if 1 > 0:\n\tprint of nope\n"),
                              SHUTDOWN, EXIT]))
    e3 = [x for x in (d or []) if x.get("code") == "E003"]
    check("LSP E003 diagnostic on a TAB-indented line spans the name's bytes (#1343)",
          len(e3) == 1 and e3[0]["range"]["start"] == {"line": 1, "character": 10}
          and e3[0]["range"]["end"] == {"line": 1, "character": 14})
    with tempfile.NamedTemporaryFile("w", suffix=".eigs", delete=False) as tf:
        tf.write("if 1 > 0:\n\tx is @\n")
    try:
        p = subprocess.run([EIGS, "--lint", "--json", tf.name], capture_output=True,
                           text=True, timeout=15, stdin=subprocess.DEVNULL)
    finally:
        os.unlink(tf.name)
    try:
        ds = json.loads(p.stdout)
    except ValueError:
        ds = []
    check("--lint --json error on a TAB-indented line has the byte column (#1343)",
          len(ds) == 1 and ds[0].get("line") == 2 and ds[0].get("column") == 7)

    # #880: a CRLF document must behave exactly like the LF one. The
    # JSON-RPC unescaper used to drop \r (re-emitting the backslash), so a
    # Windows document arrived with literal backslash-r in its text and
    # produced one bogus syntax error and ZERO real diagnostics.
    crlf_src = "a is 1\nb is 2\nc is undefined_thing\n"
    lf_diags = diagnostics(converse([did_open(crlf_src)]))
    crlf_diags = diagnostics(converse([did_open(crlf_src.replace("\n", "\r\n"))]))

    def shape(ds):
        return sorted((d["range"]["start"]["line"], d["range"]["start"]["character"],
                       d.get("code", ""), d["message"]) for d in ds)

    check("CRLF document yields real diagnostics, not a syntax error (#880)",
          len(crlf_diags) > 0 and
          not any("unexpected character" in d["message"] for d in crlf_diags))
    check("CRLF document diagnostics match the LF ones exactly (#880)",
          shape(crlf_diags) == shape(lf_diags))

    # #1341: the scope table used to stop at 256 and say nothing. A rename of
    # the global then rewrote a later define's same-named parameter. The file
    # mixes defines, lambdas and fors so every scope kind draws from the one
    # table; the late define sits past that old cap. Its `local y` makes the
    # wrong edit change behaviour: g(y) returns y + y, not x + y.
    parts = ["x is 1"]
    for i in range(100):
        parts.append("define d%d() as:\n    return 0" % i)
    for i in range(100):
        parts.append("lam%d is (a) => a" % i)
    for i in range(60):
        parts.append("for q%d in [0]:\n    t%d is 0" % (i, i))
    g_src = "define g(x) as:\n    local y is 10\n    return x + y\n"
    parts.append(g_src.rstrip("\n"))
    parts.append("print of x")
    parts.append("print of (g of 2)")
    wide = "\n".join(parts) + "\n"
    wide_applied = apply_rename(wide, rename_result(wide, 50, 0, 0, "y"))
    check("rename past 256 scopes leaves the late define untouched (#1341)",
          wide_applied is not None and g_src in wide_applied)
    check("rename past 256 scopes still renames the global (#1341)",
          wide_applied == wide.replace("x is 1\n", "y is 1\n", 1)
                              .replace("print of x\n", "print of y\n"))
    wide_orig = run_eigs(wide)
    check("renamed wide program prints what the original printed (#1341)",
          wide_orig == (0, "1\n12\n") and run_eigs(wide_applied or "") == wide_orig)

    # #1341, same shape one level down: each scope's bind list was capped at
    # 32 names of at most 47 bytes. A 33rd binding, or a 60-byte one, went
    # unrecorded and the rename rewrote it along with the global.
    locals31 = "".join("    local l%d is 0\n" % i for i in range(31))
    long_name = "v" * 60
    for label, name, pre in (("a 33rd binding", "x", locals31),
                             ("a 60-byte binding", long_name, "")):
        body = ("define h(a) as:\n%s    local %s is a\n    local y is 10\n"
                "    return %s + y\n" % (pre, name, name))
        src = "%s is 1\n%sprint of %s\nprint of (h of 2)\n" % (name, body, name)
        got = apply_rename(src, rename_result(src, 51, 0, 0, "y"))
        check("rename leaves %s of a shadowing define untouched (#1341)" % label,
              got == src.replace(name + " is 1\n", "y is 1\n", 1)
                        .replace("print of %s\n" % name, "print of y\n")
              and run_eigs(src) == (0, "1\n12\n") == run_eigs(got))

    # #1251/#1337: a newline inside a string literal, f-string text or an
    # f-string interpolation is a physical line. The lexer used to leave its
    # line counter behind there, so every later token sat one line early per
    # swallowed newline: a rename on the line after landed nowhere (or on the
    # wrong bytes) and diagnostics pointed at the wrong line.
    ml_doc = ('s is "a\nb"\nu is f"c\n{1}"\nx is 1\nt is f"{x +\n 1}"\n'
              'print of x\nprint of t\n')
    ml_applied = apply_rename_bytes(ml_doc, rename_result(ml_doc, 52, 4, 0, "y"))
    check("rename after multi-line literals edits every use (#1251)",
          ml_applied == ml_doc.replace("x", "y"))
    check("renamed multi-line-literal program prints what the original printed (#1251)",
          run_eigs(ml_doc) == (0, "1\n2\n") and run_eigs(ml_applied or "") == (0, "1\n2\n"))
    ml_diag = diagnostics(converse([INIT, did_open('s is "a\nb"\nt is f"{1 +\n 2}"\nq is )\n'),
                                    SHUTDOWN, EXIT]))
    check("diagnostic after multi-line literals is on its physical line (#1251)",
          bool(ml_diag) and ml_diag[0]["range"]["start"]["line"] == 4)

    # #1336: an over-long URI is REFUSED, never stored cut. A cut key is a URI
    # the client never sent, and char[4096] can end it mid-character. The
    # client gets a showMessage error naming the limit, nothing is published
    # under any URI, and later requests find no document: neither the long URI
    # nor its 4095-byte prefix (the key the old code stored).
    long_uri = "file:///" + "a" * (4100 - len("file:///"))
    long_open = did_open("x is 1\n")
    long_open["params"]["textDocument"]["uri"] = long_uri
    long_r = converse([
        INIT, long_open,
        {"jsonrpc": "2.0", "id": 60, "method": "textDocument/documentSymbol",
         "params": {"textDocument": {"uri": long_uri[:4095]}}},
        {"jsonrpc": "2.0", "id": 61, "method": "textDocument/definition",
         "params": {"textDocument": {"uri": long_uri},
                    "position": {"line": 0, "character": 0}}},
        SHUTDOWN, EXIT])
    shown = [r["params"] for r in long_r if r.get("method") == "window/showMessage"]
    check("didOpen with a 4100-byte URI is refused with an error naming the limit (#1336)",
          len(shown) == 1 and shown[0].get("type") == 1
          and "4100 bytes" in shown[0].get("message", "")
          and "4095-byte limit" in shown[0].get("message", ""))
    check("a refused URI publishes no diagnostics under any URI (#1336)",
          not any(r.get("method") == "textDocument/publishDiagnostics" for r in long_r))
    check("no document is stored under the refused URI or its cut prefix (#1336)",
          (by_id(long_r, 60) or {}).get("result") == []
          and by_id(long_r, 61) is not None
          and by_id(long_r, 61).get("result") is None)

    # #1376: C strings cannot represent the NUL decoded from \u0000. The
    # shared lenient JSON decoder substitutes U+FFFD, but that must not turn a
    # client's document key into a different URI. Refuse it visibly instead.
    nul_open = did_open("x is )\n")
    nul_open["params"]["textDocument"]["uri"] = "file:///a\x00tail"
    nul_r = converse([INIT, nul_open, SHUTDOWN, EXIT])
    nul_shown = [r["params"] for r in nul_r if r.get("method") == "window/showMessage"]
    check("didOpen refuses a URI whose JSON decoding is lossy (#1376)",
          len(nul_shown) == 1 and nul_shown[0].get("type") == 1
          and "URI" in nul_shown[0].get("message", "")
          and "NUL" in nul_shown[0].get("message", "")
          and not any(r.get("method") == "textDocument/publishDiagnostics" for r in nul_r))

    # The fixed document table is a server limit, not a reason for the 65th
    # didOpen notification to disappear silently. Name the limit to the client.
    many_opens = []
    for i in range(65):
        msg = did_open("x is 1\n")
        msg["params"]["textDocument"]["uri"] = "file:///limit-%d.eigs" % i
        many_opens.append(msg)
    many_r = converse([INIT] + many_opens + [SHUTDOWN, EXIT])
    many_shown = [r["params"] for r in many_r if r.get("method") == "window/showMessage"]
    check("the 65th didOpen reports the 64-document limit (#1376)",
          len(many_shown) == 1 and many_shown[0].get("type") == 1
          and "64-document limit" in many_shown[0].get("message", ""))

    # #1336 calibration. With the URI refused, no text a client or a source
    # file supplies reaches a fixed eigenlsp buffer's edge: parse messages are
    # ASCII (token-type names, ASCII identifiers, non-ASCII bytes spelled
    # \xNN), the syntax-error text is a strbuf, and json_escape_to has no
    # limit. So this drives eigs_json_escape_append AT its limit directly,
    # through the one caller that passes one: `--lint --json` escaping a file
    # path into pesc[1024] (limit 1023). A 2-byte character, a quote and a
    # backslash each start at byte 1022, where only one byte is left: each
    # must be dropped whole, and the output must be strict UTF-8 JSON.
    head = "/nonexistent-1336/"
    fill = head + "a" * (1022 - len(head))
    for label, ch in (("a 2-byte character", "\u00e9"), ("a quote", '"'),
                      ("a backslash", "\\")):
        lp = subprocess.run([EIGS, "--lint", "--json", fill + ch + "zz"],
                            capture_output=True, timeout=15)
        try:
            items = json.loads(lp.stdout.decode("utf-8"))
        except ValueError as e:     # UnicodeDecodeError is a ValueError
            items = None
            print("    #1336 %s: %s" % (label, e))
        check("--lint --json path cut at the escape limit drops %s whole (#1336)" % label,
              isinstance(items, list) and len(items) == 1
              and items[0].get("file") == fill and items[0].get("code") == "E000")

    # If the LSP was built under a sanitizer, fail on any report it emitted.
    check("no sanitizer reports from the LSP process", not SANITIZER_HITS)
    if SANITIZER_HITS:
        print("  ---- sanitizer output (first hit) ----")
        print("\n".join(SANITIZER_HITS[0].splitlines()[:40]))

    print("")
    print("Results: %d passed, %d failed" % (PASS, FAIL))
    return 1 if FAIL else 0


if __name__ == "__main__":
    # An early return or sys.exit(0) inside main still has to meet the pin.
    try:
        status = main()
    except SystemExit as exc:
        if exc.code:
            raise
        status = 0
    if PASS + FAIL != EXPECTED_CHECKS:
        print("  FAIL: LSP check count %d, expected %d" % (PASS + FAIL, EXPECTED_CHECKS))
        sys.exit(1)
    sys.exit(status)
