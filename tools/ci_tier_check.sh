#!/bin/bash
# Required checks must be produced once, on pull_request and merge_group, and
# a required path must not run work only on push (#1264). A job skipped by its
# if: is a satisfied check. Missing PyYAML is exit 2, never a pass. --live
# diffs the ruleset read-only and is not run in CI.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WF_DIR="${CI_TIER_WF_DIR:-$ROOT/.github/workflows}"
REQ_FILE="${CI_TIER_REQUIRED:-$ROOT/.github/required-checks.txt}"
ACTION_ROOT="${CI_TIER_ACTION_ROOT:-$ROOT}"
check() {
    [ -f "$WF_DIR/ci.yml" ] && [ -f "$REQ_FILE" ] \
        || { echo "ci-tier: INSTRUMENT ERROR — ci.yml or required-checks.txt missing"; return 2; }
    CT_AWK=$(awk '/^jobs:/ {j=1; next} j && /^[^ #]/ {j=0}
                  j && /^  [A-Za-z0-9_-]+:[[:space:]]*(#.*)?$/ {n++} END {print n+0}' "$WF_DIR/ci.yml") \
    CT_GREP=$(grep -cvE '^(#|$)' "$REQ_FILE") CT_WF="$WF_DIR" CT_REQ="$REQ_FILE" CT_ACTION_ROOT="$ACTION_ROOT" \
    CT_SELFTESTS="${CI_TIER_SELFTESTS:-$ROOT/tools/selftests.sh}" python3 -B - "$ROOT/tools" <<'PY'
import ast, hashlib, itertools, os, re, sys; from fnmatch import fnmatchcase
sys.path.insert(0, sys.argv[1])
from pathlib import Path
from ci_tier_conditions import condition_expression
def instrument(m): print(f"ci-tier: INSTRUMENT ERROR — {m}; nothing was checked"); sys.exit(2)
try:
    import yaml
except Exception as e:  # noqa: BLE001
    instrument(f"PyYAML unavailable ({e})")
bad = []
def V(code, msg): bad.append(code); print(f"FAIL [{code}] {msg}")
req = [l for l in open(os.environ["CT_REQ"], encoding="utf-8").read().split("\n") if l and not l.startswith("#")]
if not req or len(req) != int(os.environ["CT_GREP"]) or len(set(req)) != len(req):
    V("vacuous", f"required-checks.txt: parsed {len(req)} names, {len(set(req))} distinct, grep counts {os.environ['CT_GREP']}")
REQ = set(req); W = {}; PERMS = {}; DOCS = {}
for fn in sorted(os.listdir(os.environ["CT_WF"])):
    if not fn.endswith((".yml", ".yaml")): continue
    try: doc = yaml.safe_load(open(os.path.join(os.environ["CT_WF"], fn), encoding="utf-8"))
    except Exception as e: instrument(f"{fn} does not load ({e.__class__.__name__})")  # noqa: BLE001
    if not isinstance(doc, dict) or not isinstance(doc.get("jobs"), dict): instrument(f"{fn} has no jobs: mapping")
    on = doc.get("on", doc.get(True))           # YAML 1.1 reads bare `on` as True
    on = {on: {}} if isinstance(on, str) else {str(k): {} for k in on} if isinstance(on, list) else \
         {str(k): (v if isinstance(v, dict) else {}) for k, v in (on or {}).items()}
    W[fn] = (on, doc["jobs"], doc.get("env") or {})
    PERMS[fn] = doc.get("permissions", "write-all")   # absent: the repository default, which may write
    DOCS[fn] = doc
def triggers(on, ev):
    if ev not in on: return False
    c = on[ev]
    if "paths" in c or "paths-ignore" in c: return False
    if "branches" in c: return any(fnmatchcase("main", str(p)) for p in c["branches"] or [])
    return not any(fnmatchcase("main", str(p)) for p in c.get("branches-ignore") or [])
def cond(x):
    # Invalid templates are reported with their job/step below. No other
    # checker should interpret part of one as an expression.
    return condition_expression(x) or ""
def needs(j): n = j.get("needs") or []; return [n] if isinstance(n, str) else list(n)
G = r"github\s*(?:\.\s*{0}\b|\[\s*['\"]{0}['\"]\s*\])"
PR_ATOM = re.compile(G.format("event_name") + r"\s*[=!]=\s*['\"]pull_request['\"]|['\"]pull_request['\"]\s*[=!]=\s*" + G.format("event_name"), re.I)
PR_BODY = re.compile(G.format("event") + r"\s*(?:\.\s*pull_request\b|\[\s*['\"]pull_request['\"]\s*\])", re.I)
PUSH_EXCLUSION = re.compile(r"^\(\s*" + G.format("event_name") + r"\s*!=\s*['\"]push['\"]\s*\)\s*&&\s*\((.*)\)$", re.I | re.S)
def without_push_exclusion(value):
    """Remove only the reviewed top-level `(event != push) && (...)` wrapper."""
    m = PUSH_EXCLUSION.fullmatch(value)
    return m.group(1).strip() if m else value
DISPATCH_ATOM = re.compile(
    G.format("event_name") + r"\s*[=!]=\s*['\"]workflow_dispatch['\"]|"
    r"['\"]workflow_dispatch['\"]\s*[=!]=\s*" + G.format("event_name"), re.I)
# An ALLOWLIST (#1787): a condition may read only github fields whose value does not depend
# on the event (push, merge_group, pull_request or workflow_dispatch). Any other field
# (ref_protected, workflow_ref, actor, sha, ...) or a bare `github` can select a lane.
INVARIANT = {"repository", "repository_owner", "repository_id", "repository_owner_id", "server_url",
             "api_url", "graphql_url", "workspace", "workflow", "job", "action", "token", "retention_days"}
GH = re.compile(r"\bgithub\b(?:\s*\.\s*([A-Za-z_][\w-]*)|\s*\[\s*['\"]([^'\"]*)['\"]\s*\])?", re.I)
def reads_event(t):
    return next((m.group(0).strip() for m in GH.finditer(t) if (m.group(1) or m.group(2) or "").lower() not in INVARIANT), None)
IND = re.compile(r"\b(env|vars)\s*(?:\.\s*|\[\s*['\"])([\w-]+)['\"]?\s*\]?|\b(needs|steps)\s*(?:\.\s*|\[\s*['\"])([\w-]+)['\"]?\s*\]?"
                 r"\s*(?:\.\s*|\[\s*['\"])(outputs|result|outcome|conclusion)['\"]?\s*\]?(?:\s*(?:\.\s*|\[\s*['\"])([\w-]+)['\"]?\s*\]?)?", re.I)
# scope/detect (#2114, #2767): merge_group takes code/spec from --all and
# release from the candidate diff. An unknown release verdict exits 1.
WAIVE = {("ci.yml", "scope", "detect"): "dd078d76db2dab62",
         # Reviewed for #2105: outputs only describe whether the exact cache
         # hit or bounded, pinned provisioning made the toolchain available.
         ("ci.yml", "spec-lean", "toolchain"): "653dcf2522f68246",
         # Reviewed for #2105 fix round: this combines provisioning and the
         # pinned Lake-cache action outcomes, and can only suppress Lean work.
         # Re-pinned for #2713: only its `if:` moved from always() to !cancelled().
         ("ci.yml", "spec-lean", "prebuild"): "45f3eba9732ca79e",
         # Reviewed for #2105 fix round, re-pinned for #2275 (actions/cache/restore
         # v6.1.0 keeps the cache-hit output): cache-hit only avoids a redundant
         # save; it cannot select whether the specification runs.
         ("ci.yml", "spec-lean", "lake-cache"): "24fc7d1f0082b92e"}
# #2580: every self-test worker's `select` step is one reviewed step but for its shard's name, so it is
# pinned once, with the name taken out (select_pin); n only says whether the shard has rows. A new
# shard's worker needs no pin of its own.
SELECT_PIN = "8085de877eefc7cb"
def select_pin(st):
    """(hash, shard) of a self-test worker's `select` step with its shard's name taken out, or (None, None)."""
    m = re.search(r" --list --shard ([\w-]+) ", str(st.get("run", "")))
    if not m: return None, None
    t = dict(st, run=str(st["run"]).replace(f" --list --shard {m.group(1)} ", " --list --shard {shard} "))
    return hashlib.sha256(yaml.safe_dump(t, sort_keys=True).encode()).hexdigest()[:16], m.group(1)
used = set()
def exprs(v): return re.findall(r"\$\{\{(.*?)\}\}", str(v), re.S)
def bad_expr(e, wf, jid, pr_ok, depth=0):
    """Why expression `e` (in wf:jid) may differ between push and merge_group, or None."""; t = DISPATCH_ATOM.sub("_", PR_BODY.sub("_", PR_ATOM.sub("_", e)) if pr_ok else e)
    hit = reads_event(t)
    if hit: return f"`{e.strip()}` reads `{hit}`, not one of the event-invariant github fields"
    if re.search(r"\b(env|vars|steps|needs)\b", IND.sub("_", t), re.I): return f"`{e.strip()}` reads a context this gate cannot resolve"
    for m in IND.finditer(t):
        (ctx, name, kind, job, field, key), j = m.groups(), W[wf][1].get(jid, {})
        if ctx == "vars" or depth > 4: return f"`{m.group(0)}` cannot be resolved"
        if ctx == "env":
            vals = [str(d[name]) for d in [s.get("env") for s in j.get("steps") or [] if isinstance(s, dict)] + [j.get("env"), W[wf][2]]
                    if isinstance(d, dict) and name in d]
            if not vals: return f"`env.{name}` is not declared in {wf}:{jid}"
            why = next((w for v in vals for x in exprs(v) for w in [bad_expr(x, wf, jid, pr_ok, depth + 1)] if w), None)
        elif field in ("result", "outcome", "conclusion"): continue
        elif kind == "needs":
            v = (W[wf][1].get(job, {}).get("outputs") or {}).get(key)
            if v is None: return f"`needs.{job}.outputs.{key}` is not declared"
            why = next((w for x in exprs(v) for w in [bad_expr(x, wf, job, pr_ok, depth + 1)] if w), None)
        else:
            st = next((s for s in j.get("steps") or [] if isinstance(s, dict) and s.get("id") == job), None); pin = WAIVE.get((wf, jid, job))
            now = None if st is None else hashlib.sha256(yaml.safe_dump(st, sort_keys=True).encode()).hexdigest()[:16]
            if pin and now == pin: used.add((wf, jid, job)); continue
            if (wf, job) == ("ci.yml", "select") and st is not None and select_pin(st)[0] == SELECT_PIN: continue
            return (f"`steps.{job}.outputs.{key}` comes from a script that is not waived" if not pin else
                    f"`steps.{job}.outputs.{key}` comes from a waived script that changed (it now hashes to {now}): review it, then re-pin WAIVE")
        if why: return f"{m.group(0).strip()} -> {why}"
    return None
def names(jid, j):
    m = (j.get("strategy") or {}).get("matrix") if isinstance(j.get("strategy"), dict) else None; combos = [{}]
    if isinstance(m, dict):
        keys = [k for k in m if k not in ("include", "exclude")]; combos = [dict(zip(keys, v)) for v in itertools.product(*[m[k] for k in keys])] if keys else []
        combos += [i for i in m.get("include") or [] if not keys]
    out = []
    for c in combos:
        n = re.sub(r"\$\{\{\s*matrix\.([\w-]+)\s*\}\}", lambda mo: str(c.get(mo.group(1), "?")), str(j.get("name", jid)))
        if n not in out: out.append(n)
    return out
NAMES = {(wf, jid): names(jid, j) for wf, (_, js, _e) in W.items() for jid, j in js.items()}
PROD = {}
for k, ns in NAMES.items():
    for n in ns: PROD.setdefault(n, []).append(k)
def closure(wf, jid, seen):
    if (wf, jid) in seen or jid not in W[wf][1]: return
    seen.add((wf, jid))
    for n in needs(W[wf][1][jid]): closure(wf, n, seen)
required_jobs = set()
path = set()
for r in req:
    p = PROD.get(r, [])
    if len(p) != 1:
        V("unproduced" if not p else "ambiguous", f"required {r!r} has {len(p)} producing jobs {p} (0 never reports and blocks every merge)"); continue
    wf, jid = p[0]
    required_jobs.add((wf, jid))
    if not triggers(W[wf][0], "pull_request"): V("not-on-pr", f"required {r!r}: {wf} does not run on every pull_request to main")
    if not triggers(W[wf][0], "merge_group"): V("not-in-queue", f"required {r!r}: {wf} does not trigger on merge_group — it never reports in the queue")
    closure(wf, jid, path)
ci = W["ci.yml"][1]
# Every job declares its dispatch population.  This makes the population
# closed: a future job cannot silently join every proof run merely because its
# author forgot that workflow_dispatch is a non-PR event.
dispatch = W["ci.yml"][0].get("workflow_dispatch", {}).get("inputs", {}).get("lanes", {})
LANES = ("all", "asan", "tsan", "fuzz", "linux")
if dispatch.get("type") != "choice" or dispatch.get("default") != "all" or tuple(dispatch.get("options") or ()) != LANES:
    V("dispatch-input", f"ci.yml: workflow_dispatch.inputs.lanes must be the choice {LANES!r} with default 'all'; got {dispatch!r}")
MAC_WORKER = "build-and-test-macos-worker"
MAC_DISPATCH = "github.event_name == 'workflow_dispatch' && inputs.lanes == 'all'"
dispatch_jobs = {lane: [] for lane in LANES}
for jid, j in ci.items():
    if jid == "promote-main-image":
        continue                    # push-only badge/publication job, checked below
    raw = (j.get("env") or {}).get("CI_DISPATCH_LANES")
    declared = [] if raw is None else str(raw).split(",")
    if raw is None or not declared or any(x not in LANES for x in declared) or len(set(declared)) != len(declared):
        V("dispatch-declaration", f"ci.yml:{jid}: CI_DISPATCH_LANES must declare one or more unique lanes from {LANES!r}; got {raw!r}")
        continue
    if jid == "scope":
        if tuple(declared) != LANES:
            V("dispatch-scope", f"ci.yml:scope must run for every lane so validation cannot be skipped; got {declared!r}")
    else:
        expected = "github.event_name != 'workflow_dispatch' || inputs.lanes == 'all'" + \
                   "".join(f" || inputs.lanes == '{x}'" for x in declared if x != "all")
        if jid in (MAC_WORKER, "release-macos-dispatch"):
            if declared != ["all"] or cond(j.get("if", "")) != MAC_DISPATCH:
                V("dispatch-macos", f"ci.yml:{jid}: native jobs must run only on dispatch all")
        elif expected not in cond(j.get("if", "")):
            V("dispatch-gate", f"ci.yml:{jid}: job if does not contain its declared selector `{expected}`")
    for lane in LANES:
        if lane == "all" or lane in declared: dispatch_jobs[lane].append(jid)
for lane in LANES:
    if not dispatch_jobs[lane]: V("dispatch-empty", f"ci.yml: lane {lane!r} selects no jobs")
mac_jobs = [jid for jid, j in ci.items() if "macos" in str(j.get("runs-on", "")).lower() or
            any("macos" in str(row.get("os", "")).lower() for row in ((j.get("strategy") or {}).get("matrix") or {}).get("include", []) if isinstance(row, dict))]
for jid in mac_jobs:
    if (ci[jid].get("env") or {}).get("CI_DISPATCH_LANES") != "all":
        V("dispatch-macos", f"ci.yml:{jid}: macOS runners are dispatchable only in lane 'all'")
# The native macOS suite moved to nightly. Only an explicit all-lanes
# dispatch runs the CI worker. PRs and queue candidates get the same sentinel.
mac = ci.get("build-and-test-macos", {})
steps = mac.get("steps") or []
if (MAC_WORKER not in ci or MAC_WORKER not in needs(mac) or mac.get("runs-on") != "ubuntu-latest"
        or "!cancelled()" not in cond(mac.get("if", ""))
        or len(steps) != 2 or cond(steps[0].get("if")) != "github.event_name != 'workflow_dispatch'"
        or steps[0].get("run") != 'echo "Native macOS suite moved to nightly"'
        or cond(steps[1].get("if")) != "github.event_name == 'workflow_dispatch'"
        or steps[1].get("env", {}).get("MACOS_RESULT") != "${{ needs.build-and-test-macos-worker.result }}"
        or '[ "$MACOS_RESULT" = success ]' not in steps[1].get("run", "")):
    V("macos-sentinel", "ci.yml: require the Ubuntu nightly notice and the dispatch worker verdict")
nightly = W.get("nightly.yml", ({}, {}, {}))[1]
report = nightly.get("report", {})
for lane, os_name in (("macos-arm64", "macos-latest"), ("macos-intel", "macos-15-intel")):
    job = nightly.get(lane, {})
    if ("if" in job or job.get("runs-on") != os_name or job.get("continue-on-error")
            or not any(st.get("run") == "cd tests && bash run_all_tests.sh"
                       and not st.get("continue-on-error") and "if" not in st for st in job.get("steps", []))
            or lane not in needs(report) or cond(report.get("if")) != "always()"
            or not any(f"needs.{lane}.result != 'success'" in cond(st.get("if", ""))
                       for st in report.get("steps", []))):
        V("macos-nightly", f"nightly.yml:{lane}: require full suite and failure propagation through report")
# These are deliberately expensive main-lane checks.  Their required jobs must
# report a real, successful check on a PR, but may do no more than print the
# canonical deferral.  Workers behind aggregators are skipped before runner
# allocation on PRs; the aggregator is what owns the required check name.
HEAVY = {"extensions", "database", "sanitizers",
         "valgrind", "tsan", "tsan-http", "bench"}
HEAVY_WORKERS = {"sanitizer-objects", "extensions-http", "extensions-zlib",
                 "database-worker", "sanitizers-core", "tsan-core",
                 "sanitizers-pool-off", "sanitizers-pool-arms"}
# A green matrix covers only the legs GitHub created. The runner witnesses
# each leg's chunks, but cannot see a missing sibling or a duplicate index.
for jid in ("extensions-http", "database-worker"):
    worker = ci.get(jid, {})
    matrix = worker.get("strategy", {}).get("matrix", {})
    parts = ["1/3", "2/3", "3/3"]
    if matrix.get("part") != parts or "exclude" in matrix or "include" in matrix:
        V("suite-shards", f"ci.yml:{jid}: expected all parts {parts} exactly once")
    suite = [st for st in worker.get("steps", []) if "bash run_all_tests.sh" in st.get("run", "")]
    if (len(suite) != 1 or suite[0].get("if") != "needs.scope.outputs.code == 'true'" or
            suite[0].get("env", {}).get("EIGS_SUITE_SHARD") != "${{ matrix.part }}"):
        V("suite-shards", f"ci.yml:{jid}: every part must run its suite shard")
    # The union proof assumes every part uses the same assignment.
    for step in suite:
        if step.get("env", {}).get("WEIGHTS_FILE") != "tests/server_section_weights.txt":
            V("suite-shards", f"ci.yml:{jid}: all parts must use the release server weights")
    if jid == "database-worker":
        code = "needs.scope.outputs.code == 'true'"
        commands = {
            "python3 tools/float_int_census.py --check": code + " && matrix.part == '2/3'",
            'python3 tools/int_narrowing_check.py --part "${{ matrix.part }}"': code,
        }
        for command, condition in commands.items():
            owners = [st.get("if") for st in worker.get("steps", [])
                      for line in st.get("run", "").splitlines() if line.strip() == command]
            if owners != [condition]:
                V("suite-shards", f"ci.yml:{jid}: expected {command} exactly once under {condition}")
    for st in worker.get("steps", []):
        condition = str(st.get("if", ""))
        if "matrix.part" in condition and condition not in {
                f"needs.scope.outputs.code == 'true' && matrix.part == '{k}'" for k in parts}:
            V("suite-shards", f"ci.yml:{jid}: unknown part selector {condition}")
if len(ci) != int(os.environ["CT_AWK"]) or not ci:
    V("vacuous", f"ci.yml: the loader sees {len(ci)} jobs, awk sees {os.environ['CT_AWK']}")
counts = {"required": 0, "worker": 0}
for jid, j in ci.items():
    if jid == "promote-main-image":
        continue                    # deliberately not a required merge check
    if all(n in REQ for n in NAMES[("ci.yml", jid)]): counts["required"] += 1; continue
    cons = [k for k, kj in ci.items() if jid in needs(kj)]
    # Both shard matrices need the artifacts. Their required aggregator
    # must also depend directly on the producer and reject a failed build.
    if jid == "sanitizer-objects":
        if set(cons) != {"sanitizers-core", "sanitizers-pool-off", "sanitizers"}:
            V("uncovered", "sanitizer objects must feed both shard matrices and their required aggregator")
        else:
            cons = ["sanitizers"]
    if len(cons) == 1 and all(n in REQ for n in NAMES[("ci.yml", cons[0])]):
        counts["worker"] += 1; closure("ci.yml", jid, path); continue
    V("uncovered", f"ci.yml:{jid} {NAMES[('ci.yml', jid)]} is not required and not the worker of ONE required job — it can colour main without blocking the queue")
# [always]  #2713: `always()` also survives a cancel, so a superseded PR run's
#   90-minute self-test job kept running and held the concurrency group the new
#   head's run waited on. Check every job and step in ci.yml and each other
#   workflow with a job in path, including sibling jobs outside path. Follow
#   their local action steps through nested manifests (root: CI_TIER_ACTION_ROOT).
#   An `if:` whose text, as YAML loads it, names a status
#   function (the word always, cancelled, failure or success, optional whitespace,
#   then `(`, in any letter case and anywhere, including strings) passes only if one of
#   its top-level `&&` operands is exactly `!cancelled()` or `success()`, in any
#   letter case and with any whitespace between tokens. Each is false on every
#   cancelled run, so the whole `&&` is false. Only the top-level
#   `&&` is flattened, and parentheses add no node. So always(), cancelled(),
#   !failure(), !success(), failure() alone, success() || failure(),
#   x || !cancelled(), !(x && !cancelled()) and (!cancelled()) == false fail,
#   and !cancelled() && failure() passes. An `if:` naming no status function is
#   skipped: GitHub prefixes it with `success() &&`, which a cancel makes false.
#   The text match is deliberately blind to position: it over-approximates the
#   runner's own test, and a status name inside a string costs only a false red.
#   In an `if:` that names one, text outside one whole `${{ }}` (a block
#   scalar's trailing newline, a space inside quotes) makes the runner
#   evaluate the whole value as a format() string, which is true whenever it
#   is not empty, so it fails; so does such an `if:` that does not parse here,
#   and a second template never parses. A quoted `}}` or `${{` inside one
#   template is part of a string, as the runner reads it. A job or step that
#   must outlive a cancel needs an exception here, with its reason; none does
#   today.
STATUS = re.compile(r"\b(always|cancelled|failure|success)\s*\(", re.I)
EXPR_NUMBER = r"0x[0-9a-fA-F]+|0o[0-7]+|[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?"
EXPR_TOKEN = re.compile(rf"\s*(?:('(?:[^']|'')*')|({EXPR_NUMBER})|([A-Za-z_][\w-]*)|(&&|\|\||[=!<>]=|[!<>()\[\].,*]))")
def parse_if(text):
    """The syntax tree of expression `text`; raises ValueError if it does not parse.
    Precedence, loosest first: ||, &&, comparison, unary !, postfix (.name, .*,
    [expr]), primary. Parentheses return their inner node; call names are lowered."""
    toks, pos, i = [], 0, 0
    while text[pos:].strip():
        m = EXPR_TOKEN.match(text, pos)
        if not m: raise ValueError(f"unexpected {text[pos:].strip()[:12]!r}")
        toks.append(next(g for g in m.groups() if g is not None)); pos = m.end()
    def peek(): return toks[i] if i < len(toks) else None
    def take(t=None):
        nonlocal i
        if i >= len(toks) or t not in (None, toks[i]): raise ValueError(f"expected {t or 'an operand'} at token {i}")
        i += 1; return toks[i - 1]
    def name(t): return t[0].isalpha() or t[0] == "_"
    def primary():
        t = take()
        if t == "(": n = expr(); take(")"); return n
        if t.startswith("'") or re.fullmatch(EXPR_NUMBER, t): return ("literal", t)
        if not name(t): raise ValueError(f"unexpected {t!r}")
        if peek() != "(": return ("name", t)
        take("("); args = []
        if peek() != ")":
            args.append(expr())
            while peek() == ",": take(","); args.append(expr())
        take(")"); return ("call", t.lower(), args)
    def postfix():
        n = primary()
        while peek() in (".", "["):
            if take() == "[": n = ("index", n, expr()); take("]")
            elif peek() == "*" or (peek() and name(peek())): n = ("property", n, take())
            else: raise ValueError(f"bad property at token {i}")
        return n
    def unary():
        if peek() != "!": return postfix()
        take(); return ("not", unary())
    def level(ops, sub):
        n = sub()
        while peek() in ops: op = take(); n = (op, n, sub())
        return n
    def compare(): return level(("==", "!=", "<", "<=", ">", ">="), unary)
    def conj(): return level(("&&",), compare)
    def expr(): return level(("||",), conj)
    n = expr()
    if i != len(toks): raise ValueError(f"unexpected {toks[i]!r} at token {i}")
    return n
def and_operands(n): return and_operands(n[1]) + and_operands(n[2]) if n[0] == "&&" else [n]
# [required-run] #2766. Prove the condition true on BOTH non-cancelled
# events. Unknown atoms prove nothing, but a true arm of || suffices (e.g.
# the dispatch selector). Do not treat a worker result as a constant.
NOT_CANCELLED = parse_if("!cancelled()")
SUCCESS = parse_if("success()")
AFTER_FAILURE = (NOT_CANCELLED, parse_if("always()"))
EVENT_GUARDS = (parse_if("github.event_name != 'push'"), parse_if("github.event_name != 'workflow_dispatch'"))
CODE_GUARD = parse_if("needs.scope.outputs.code == 'true'")
def runs_on_both(node, aggregator, allow_code):
    op = node[0]
    if op == "&&":
        return runs_on_both(node[1], aggregator, allow_code) and runs_on_both(node[2], aggregator, allow_code)
    if op == "||":
        return runs_on_both(node[1], aggregator, allow_code) or runs_on_both(node[2], aggregator, allow_code)
    if op == "name": return node[1].lower() == "true"
    if node in EVENT_GUARDS or node in AFTER_FAILURE: return True
    if node == CODE_GUARD: return allow_code
    return not aggregator and node == SUCCESS

def required_run(wf, jid, tree):
    job = W[wf][1][jid]
    deps = needs(job)
    aggregator = any(name not in REQ for dep in deps for name in NAMES.get((wf, dep), [dep]))
    # Without a status function Actions adds success() implicitly. Even
    # an unconditional true would then skip after a failed/skipped worker.
    if aggregator and not any(n in AFTER_FAILURE for n in and_operands(tree)):
        return False
    # bad_expr checks the detect step against WAIVE. Also check the wiring:
    # a constant or a different output would otherwise inherit that waiver.
    allow_code = (wf == "ci.yml" and jid in ("jit-differential", "replay-differential", "observer-oracle")
                  and not aggregator and "scope" in deps
                  and (ci.get("scope", {}).get("outputs") or {}).get("code") == "${{ steps.detect.outputs.code }}")
    return runs_on_both(tree, aggregator, allow_code)

def check_condition(site, value, required=None):
    raw = str(value)
    status_check = STATUS.search(raw)
    text = condition_expression(value)
    if text is None:
        V("always" if status_check else "event-condition",
          f"{site}: `if:` {raw!r} has text outside one whole `${{{{ }}}}` or an invalid template; "
          "write the bare condition or one complete template (#2777)")
        return
    if not status_check and not required: return
    try: tree = parse_if(text)
    except ValueError as e:
        V("required-run" if required else "always", f"{site}: `if:` does not parse ({e}), so its outcome cannot be checked")
        return
    if required and not required_run(*required, tree):
        V("required-run", f"{site}: cannot prove `{text}` runs on pull_request and merge_group. "
          "A skipped required job passes. Use !cancelled() for aggregators so they run even after failed or skipped workers (#2766)")
        return
    if not status_check: return
    if not any(o in (NOT_CANCELLED, SUCCESS) for o in and_operands(tree)):
        V("always", f"{site}: `if:` names a status function but no top-level `&&` operand is `!cancelled()` or `success()`, "
                    "so the rule cannot show that it stops on a cancel (#2713); add `!cancelled() &&` or write an exception here with its reason")

action_root = Path(os.environ["CT_ACTION_ROOT"]).resolve()
def check_cancel_steps(steps, source, job, seen):
    for i, step in enumerate(steps):
        site = f"{source} step {i}"
        if not isinstance(step, dict):
            V("always", f"{site}: expected a step mapping")
            continue
        uses = step.get("uses", "")
        site += f" ({step.get('name', uses or '?')})"
        check_condition(site, step.get("if", ""))
        if not isinstance(uses, str) or not uses.startswith("./"): continue
        try:
            directory = action_root / uses
            manifest = next((directory / name for name in ("action.yml", "action.yaml") if (directory / name).is_file()), None)
            if manifest is None:
                raise ValueError("missing action.yml or action.yaml")
            relative = manifest.resolve().relative_to(action_root)
            if relative in seen: continue
            seen.add(relative)
            with manifest.open(encoding="utf-8") as f:
                doc = yaml.safe_load(f)
            runs = doc.get("runs") if isinstance(doc, dict) else None
            if not isinstance(runs, dict) or not isinstance(runs.get("using"), str):
                raise ValueError("missing runs.using")
            if runs["using"].lower() != "composite": continue
            if not isinstance(runs.get("steps"), list):
                raise ValueError("missing runs.steps list")
        except (OSError, ValueError, RuntimeError, yaml.YAMLError) as e:
            V("always", f"{site}: cannot read local action {uses}: {e}")
            continue
        check_cancel_steps(runs["steps"], f"{job} {relative}", job, seen)

for wf in sorted({"ci.yml"} | {wf for wf, _ in path}):
    for jid, j in W[wf][1].items():
        job = f"{wf}:{jid}"
        required = (wf, jid) if (wf, jid) in required_jobs else None
        check_condition(f"{job} job", j.get("if", "true"), required)
        check_cancel_steps(j.get("steps") or [], job, job, set())
for wf, jid in sorted(path):
    j = W[wf][1][jid]
    jc = cond(j.get("if", ""))
    # Heavy workers are the one safe job-level exception: their sole required
    # consumer is a !cancelled() aggregator which prints the PR deferral and, on
    # merge_group, rejects any result other than worker success.
    worker_defer = wf == "ci.yml" and jid in HEAVY_WORKERS and "github.event_name != 'pull_request'" in jc
    # ci.yml's required graph is queue/PR/dispatch-only.  Every incumbent job
    # excludes push; the sole push job is validated separately below.
    queue_condition = without_push_exclusion(jc) if wf == "ci.yml" else jc
    why = None if worker_defer else bad_expr(queue_condition, wf, jid, False)
    if why: V("event-condition", f"{wf}:{jid}: job-level `if:` — {why}; a job skipped in the queue or on a PR is a satisfied check")
    vals = [(k, v) for d in (j.get("env"), j.get("outputs"), W[wf][2]) if isinstance(d, dict) for k, v in d.items()]
    vals += [("strategy", yaml.safe_dump(j.get("strategy") or {}))] + [(k, v) for st in j.get("steps") or []
             if isinstance(st, dict) for k, v in (st.get("env") or {}).items()]
    for k, v in vals:
        for x in exprs(v):
            if reads_event(PR_BODY.sub("_", PR_ATOM.sub("_", x))):
                V("event-condition", f"{wf}:{jid}: `{k}: ${{{{{x}}}}}` derives a value from the event")
    if j.get("continue-on-error") not in (None, False): V("continue-on-error", f"{wf}:{jid} sets continue-on-error: its failure would not fail the check")
    for i, st in enumerate(j.get("steps") or []):
        if not isinstance(st, dict): continue
        why = bad_expr(cond(st.get("if", "")), wf, jid, True)
        if why: V("event-condition", f"{wf}:{jid} step {i} ({st.get('name', st.get('uses', '?'))}): `if:` — {why}; only `github.event_name ==/!= 'pull_request'` may select the lane")
        if st.get("continue-on-error") not in (None, False): V("continue-on-error", f"{wf}:{jid} step {i} ({st.get('name', '?')}) sets continue-on-error")
for jid in sorted(HEAVY):
    if jid not in ci:
        V("heavy-missing", f"ci.yml:{jid}: declared heavy required job is missing")
        continue
    steps = [s for s in ci[jid].get("steps") or [] if isinstance(s, dict)]
    deferred = [s for s in steps if cond(s.get("if", "")) == "github.event_name == 'pull_request'"
                and "deferred to merge queue" in str(s.get("run", ""))]
    if len(deferred) != 1:
        V("heavy-deferral", f"ci.yml:{jid}: expected exactly one pull_request step printing 'deferred to merge queue', found {len(deferred)}")
    merge_work = 0
    for i, st in enumerate(steps):
        if st in deferred: continue
        c = cond(st.get("if", ""))
        # An unguarded checkout/setup silently makes the PR lane expensive;
        # a push-only condition is already rejected by bad_expr above.
        if not PR_ATOM.search(c) or "!=" not in c:
            V("heavy-on-pr", f"ci.yml:{jid} step {i} ({st.get('name', st.get('uses', '?'))}) is not excluded from pull_request")
        else:
            merge_work += 1
    if merge_work == 0:
        V("heavy-no-merge-work", f"ci.yml:{jid}: defers but has no work selected for merge_group")
for jid in sorted(HEAVY_WORKERS):
    if jid not in ci:
        V("heavy-missing", f"ci.yml:{jid}: declared heavy worker is missing")
    elif "github.event_name != 'pull_request'" not in cond(ci[jid].get("if", "")):
        V("heavy-worker", f"ci.yml:{jid}: worker must skip pull_request and run in merge_group")
# The only registry writer in ci.yml is the post-merge promotion job.
# PRs (forks included), dispatches and queue runs consume the committed digest.
def writes(p): return p == "write-all" or (isinstance(p, dict) and "write" in p.values())
INPUTS = {"docker/setup-buildx-action": set(), "docker/login-action": {"registry", "username", "password"}}
if W["ci.yml"][0].get("push") != {"branches": ["main"]}:
    V("ci-main", f"ci.yml: on.push is {W['ci.yml'][0].get('push')!r}, not exactly branches: [main]")

promote = ci.get("promote-main-image") or {}
promote_steps = [s for s in promote.get("steps") or [] if isinstance(s, dict)]
promote_runs = [s for s in promote_steps if "run" in s]
if cond(promote.get("if", "")) != "github.event_name == 'push'":
    V("ci-main", "ci.yml:promote-main-image must run only on push")
if promote.get("permissions") != {"contents": "read", "actions": "read", "packages": "write"}:
    V("ci-main", f"ci.yml:promote-main-image permissions are {promote.get('permissions')!r}; expected contents/actions read and packages write")
if len(promote_runs) != 1:
    V("ci-main", f"ci.yml:promote-main-image must have exactly one reviewed script, found {len(promote_runs)}")
else:
    ps = str(promote_runs[0]["run"])
    promote_pin = hashlib.sha256(yaml.safe_dump(promote_runs[0], sort_keys=True).encode()).hexdigest()[:16]
    if promote_pin != "afefa0b39a7eaf78":
        V("writer-actions", f"ci.yml:promote-main-image reviewed script changed (now {promote_pin}); review and re-pin it")
    required = [
        "actions/workflows/ci.yml/runs?head_sha=$SHA&event=merge_group&status=completed",
        '.head_sha == $sha and .event == "merge_group" and .conclusion == "success"',
        "$api/git/ref/heads/main", '[ "$tip" != "$SHA" ]',
        'actions/runs/$verified_run/artifacts?per_page=100', 'select(.name == "dev-image-digest"',
        'docker buildx imagetools create --tag "$base:ci-main" "$base@$digest"',
    ]
    missing = [x for x in required if x not in ps]
    positions = [ps.find(x) for x in required]
    if missing or positions != sorted(positions):
        V("ci-main", f"ci.yml:promote-main-image must verify exact-SHA merge_group success, then main tip, then read that run's digest artifact and promote base@digest; missing/out-of-order {missing or positions}")
PULL_STEP = "Prove the pinned image pulls by digest"
PULL_PIN = "fc59af4027efad67"
def step_pin(st): return hashlib.sha256(yaml.safe_dump(st, sort_keys=True).encode()).hexdigest()[:16]
dev = ci.get("dev-image") or {}
dev_steps = dev.get("steps") or []
proofs = [step for step in dev_steps if step.get("name") == PULL_STEP]
if len(proofs) != 1 or step_pin(proofs[0]) != PULL_PIN:
    V("image-pull", f"ci.yml:dev-image requires one reviewed {PULL_STEP!r} step (#2385)")
# Each of these steps contributes to the proof: adding a build before the
# manifest check could make the image tested differ from the one exported.
# Normalize only action revisions so Dependabot can update them independently.
def image_step_key(st):
    if "uses" in st:
        st = dict(st, uses=str(st["uses"]).split("@")[0])
    return step_pin(st)
image_steps = [
    "2058acc667a058c9",  # checkout
    "ac5134fbeb36ba91",  # resolve the committed image, on forks too
    "c39b93780909a0d5",  # deny the Debian mirror on the queue
    PULL_PIN,
    "dad6e134a9197a0b",  # compare the installed packages offline
    "c08ac5c4ebe75ff4",  # record the queue digest
    "40b11ca8ec148b6e",  # publish the digest for the push attestation
]
if [image_step_key(st) for st in dev_steps] != image_steps:
    V("image-lock", "ci.yml:dev-image must resolve, pull and verify the committed image without rebuilding it (#2776)")
if dev.get("outputs") != {"image": "${{ steps.ref.outputs.image }}", "digest": "${{ steps.ref.outputs.digest }}"}:
    V("image-tie", "ci.yml:dev-image must export the committed image and digest used by its pull proof")
SHELL_ENV = re.compile(r"(PATH|BASH_ENV|ENV|SHELLOPTS|BASHOPTS)\Z|GIT_|BASH_FUNC_|LD_|PYTHON", re.I)
for scope, opts in (("workflow", DOCS["ci.yml"]), ("dev-image", dev), ("promote-main-image", promote)):
    env = opts.get("env") or {}
    bad_env = [k for k in env if SHELL_ENV.match(str(k)) or re.match(r"GITHUB_|DOCKER_", str(k), re.I)]
    if opts.get("defaults") or bad_env:
        V("image-lock", f"ci.yml:{scope}: shell defaults or environment overrides {bad_env} may redirect the image check")
writers = []
for jid, j in ci.items():
    if "container" in j:
        container = j["container"]
        image = container.get("image") if isinstance(container, dict) else container
        if not re.fullmatch(r"\s*\$\{\{\s*needs\.dev-image\.outputs\.image\s*\}\}\s*", str(image)):
            V("image-tie", f"ci.yml:{jid} container image {image!r} must use needs.dev-image.outputs.image")
        if "dev-image" not in needs(j):
            V("image-tie", f"ci.yml:{jid} container job must include dev-image in needs")
    if not writes(j["permissions"] if "permissions" in j else PERMS["ci.yml"]): continue
    writers.append(jid)
    if jid != "promote-main-image":
        V("writer-actions", f"ci.yml:{jid}: only post-merge promotion may hold write permissions")
    for i, st in enumerate(j.get("steps") or []):
        u = str(st.get("uses", "")).strip()
        if u:
            ident = u.split("@")[0].lower()
            if ident not in INPUTS or set(st.get("with") or {}) - INPUTS[ident]:
                V("writer-actions", f"ci.yml:{jid} step {i}: unreviewed writer action or inputs for {u!r}")
        elif st not in promote_runs:
            V("writer-actions", f"ci.yml:{jid} step {i}: unreviewed writer step")
def strings(x):
    if isinstance(x, str): yield x
    elif isinstance(x, dict):
        for k, v in x.items(): yield from strings(k); yield from strings(v)
    elif isinstance(x, list):
        for v in x: yield from strings(v)
SECRET = re.compile(r"\bsecrets\b(?:\s*\.\s*([A-Za-z_][\w-]*)|\s*\[\s*['\"]([^'\"]*)['\"]\s*\])?", re.I)
for x in {e for v in strings(DOCS["ci.yml"]) for e in exprs(v)}:
    for m in SECRET.finditer(x):
        if (m.group(1) or m.group(2) or "").upper() != "GITHUB_TOKEN":
            V("secrets", f"ci.yml reads `{m.group(0)}` in `${{{{{x.strip()}}}}}`: only secrets.GITHUB_TOKEN may appear, so permissions: alone decide what ci.yml can write")
for jid, j in ci.items():
    if "secrets" in j: V("secrets", f"ci.yml:{jid} passes secrets ({j['secrets']!r}) to a reusable workflow")
# [selftest-shards]  #2580: tools/selftests.sh runs the selected rows in one ci.yml worker per shard, all
#   at once; selftests_selection_selftest.sh proves that the shards partition every row. The shards are
#   read from SHARD_NAMES in tools/selftests.sh, so a new shard needs its entries there, its worker job,
#   gate-selftests' needs: and Require lines and its docs rows (docs/internals/CI.md, "When the job budget
#   fails"). For each shard:
#   - one job runs it, from exactly one SHARD_RUN step, after that job's one `select` step, which
#     is the reviewed selection (SELECT_PIN) of that shard: above it, steps.select.outputs.n is null, so
#     the run step is skipped and the job succeeds without its rows;
#   - a step that names the driver or precheck is a worker's pinned select or run step, or the reviewed
#     precheck step (PRECHECK_PIN, which sets PRECHECK_SELFTESTS=0, so precheck runs no row). Its text
#     (every key and value but name:) names the driver if it holds selftests.sh, and precheck if it holds
#     precheck.sh or make (gmake, $(MAKE)) and then precheck on one line, once backslash-newlines are
#     joined and every quote, `$` before a quote and backslash is deleted (named()). The shell is not
#     read: deleting only brings characters together, so a name split by a continuation, quotes or an
#     escape still counts, and so does one in a comment or a quoted string. What it does not see, review
#     holds: a name the step's own text does not spell, which an expansion builds (a variable, a
#     substitution, a glob or brace pattern, an ANSI-C escape) or another program assembles; a script
#     file or an action that runs the driver or precheck; a row's own command run directly;
#   - the workflow, worker and container cannot set SHELL_ENV names or pass Docker environment flags
#     (#2770). Bash reads BASH_ENV before the driver starts. The driver selects rows with git and its
#     Python isolation does not extend to the rows. Only the compiler guard's two reviewed run lines
#     may name GITHUB_ENV or GITHUB_PATH. Review covers writes through a script, an action or a computed
#     name, and edits to the tree including the dev image's Dockerfile. This rule omits GITHUB_* from
#     its env checks. The runner sets GITHUB_ACTIONS=true for every process it starts, Docker included,
#     passes it into a container step as a bare `-e KEY`, and rewrites GITHUB_EVENT_NAME from the github
#     context before each run step (actions/runner 34c96b71: ProcessInvoker.cs:282, StepHost.cs:211-216,
#     ScriptHandler.cs:290-297), so such a name cannot reach the budget;
#   - no defaults: can swap the shell a worker or gate-selftests runs in.
#   The required gate-selftests needs each worker. [required-run] checks its job-level if:.
#   A step of it that reads a worker's result holds only name, env bound to
#   `${{ needs.<job>.result }}`, and run lines `test "$VAR" = success || { echo "::error::TEXT"; exit 1; }`.
#   Its other steps (spec Lean's) are not held here: tools/selftests.sh, for its ci-step row, requires
#   that one to read needs.spec-lean.result and run a success test on a line that is not a comment.
def shard_names(path):
    """SHARD_NAMES, read from the Python of tools/selftests.sh without running it."""
    try: src = open(path, encoding="utf-8").read()
    except OSError as e: instrument(f"cannot read {path} ({e.__class__.__name__})")
    m = re.search(r"<<'PY'\n(.*?)\nPY\n", src, re.S)
    try: body = ast.parse(m.group(1)).body if m else []
    except SyntaxError: body = []
    found = [n.value for n in body if isinstance(n, ast.Assign) and [getattr(t, "id", None) for t in n.targets] == ["SHARD_NAMES"]]
    try: names = ast.literal_eval(found[0]) if len(found) == 1 else None
    except ValueError: names = None
    if not isinstance(names, tuple) or not names or len(set(names)) != len(names) or \
            not all(isinstance(x, str) and re.fullmatch(r"[\w-]+", x) for x in names):
        instrument(f"{path} has no single SHARD_NAMES tuple of distinct shard names")
    return names
SHARD_RUN = {"if": "steps.select.outputs.n != '0'", "name": "Self-tests for changed gates",
             "run": "bash tools/selftests.sh --changed '${{ steps.select.outputs.base }}' --shard %s"}
TEST_LINE = re.compile(r'test "\$(\w+)" = success \|\| \{ echo "::error::[^"$`\\]*\$\1\b[^"$`\\]*"; exit 1; \}')
# The rows worker's `Contributor precheck` step, reviewed: it runs precheck with PRECHECK_SELFTESTS=0, so
# precheck runs no self-test row. A hash of the whole step (step_pin), as PULL_PIN is.
PRECHECK_PIN = "a4ea9ff07c7b7ae2"
NAMED = re.compile(r"^.*(?:selftests\.sh|precheck\.sh|\bg?make\b.*\bprecheck\b).*$", re.M)
def named(st):
    """The first line of a step's text (every key and value but its name:) that names the driver or
    precheck, or None. The text has its backslash-newlines joined and every quote, `$` before a quote and
    backslash deleted. Deleting only brings characters together, so a name the shell reads through a
    continuation, quotes or an escape still matches, and so does a name in a comment."""
    t = "\n".join(strings({k: v for k, v in st.items() if k != "name"}))
    t = re.sub(r"\$?['\"]|\\", "", t.replace("\\\n", ""))
    m = NAMED.search(re.sub(r"\$(?:\(MAKE\)|\{MAKE\}|MAKE\b)", "make", t))
    return m.group(0).strip() if m else None
GUARD_LINES = {
    'echo "$GITHUB_WORKSPACE/tools/cc-guard-bin" >> "$GITHUB_PATH"',
    'echo "CC_GUARD_LOG=$RUNNER_TEMP/cc-guard-$GITHUB_JOB.log" >> "$GITHUB_ENV"',
}
def check_worker_env(jid, job):
    container = job.get("container")
    if not isinstance(container, dict): container = {}   # the image may be a plain string
    for scope, obj in (("workflow", DOCS["ci.yml"]), ("job", job), ("container", container)):
        for key in obj.get("env") or {}:
            if SHELL_ENV.match(str(key)):
                V("selftest-shards", f"ci.yml:{jid}: {scope} env sets {key}, which could redirect the self-tests")
    # Docker also takes --env=..., --env-file=... and short -eNAME=value,
    # including -e after a group of boolean flags such as -it.
    options = str(container.get("options", "")).replace('"', '').replace("'", "")
    flag = re.search(r"(?<!\S)(--env(?:-file)?(?=[=\s]|$)|-[itP]*e)", options)
    if flag:
        V("selftest-shards", f"ci.yml:{jid}: container options include {flag.group()}, which can set the worker environment")
    elif "${{" in options:
        V("selftest-shards", f"ci.yml:{jid}: container options must be literal so environment flags can be checked")
    for st in job.get("steps") or []:
        if not isinstance(st, dict): continue
        for line in str(st.get("run", "")).split("\n"):
            target = re.search(r"GITHUB_ENV|GITHUB_PATH", line)
            if target and line.strip() not in GUARD_LINES:
                V("selftest-shards", f"ci.yml:{jid}: unreviewed {target.group()} line in step {st.get('name', '?')!r}: {line.strip()}")
workers, gate, tested = {}, ci.get("gate-selftests") or {}, set()
for shard in shard_names(os.environ["CT_SELFTESTS"]):
    want = dict(SHARD_RUN, run=SHARD_RUN["run"] % shard)
    found = [jid for jid, j in ci.items() if want in (j.get("steps") or [])]
    if len(found) != 1:
        V("selftest-shards", f"ci.yml: shard {shard} is run by {len(found)} jobs {found}, not 1, from a step that is exactly {want}"); continue
    workers[shard] = w = found[0]
    check_worker_env(w, ci[w])
    steps = ci[w].get("steps") or []
    run_count = steps.count(want)
    if run_count != 1:
        V("selftest-shards", f"ci.yml:{w}: shard {shard} has {run_count} run steps in its worker, expected 1")
    select = [i for i, st in enumerate(steps) if isinstance(st, dict) and st.get("id") == "select"]
    if len(select) != 1 or select[0] > steps.index(want) or select_pin(steps[select[0]]) != (SELECT_PIN, shard):
        V("selftest-shards", f"ci.yml:{w}: shard {shard}'s run step does not follow one `select` step that is the reviewed "
                             f"selection of shard {shard}: without it, steps.select.outputs.n is null and the rows are skipped")
if len(set(workers.values())) != len(workers): V("selftest-shards", f"ci.yml: the shards share a worker {workers}, so they run one after the other")
for jid, j in ci.items():
    mine = [s for s, w in workers.items() if w == jid]
    for st in j.get("steps") or []:
        if not isinstance(st, dict) or step_pin(st) == PRECHECK_PIN or mine and (
                st == dict(SHARD_RUN, run=SHARD_RUN["run"] % mine[0]) or
                st.get("id") == "select" and select_pin(st) == (SELECT_PIN, mine[0])): continue
        line = named(st)
        if line: V("selftest-shards", f"ci.yml:{jid} step {st.get('name', '?')!r} names the driver or precheck (`{line}`) but is "
                                      "not a worker's pinned select or run step or the reviewed precheck step (PRECHECK_PIN; this "
                                      f"step's pin is {step_pin(st)}): it could run rows outside their one shard; review it, then re-pin")
if DOCS["ci.yml"].get("defaults") or any(ci.get(w, {}).get("defaults") for w in [*workers.values(), "gate-selftests"]):
    V("selftest-shards", "ci.yml: a defaults: block could change the shell a self-test worker or gate-selftests runs in")
for st in gate.get("steps") or []:
    if not isinstance(st, dict) or not any(re.search(r"needs\s*(?:\.\s*|\[\s*['\"])" + re.escape(w) + r"\b", yaml.safe_dump(st)) for w in workers.values()): continue
    env = st.get("env") or {}
    bound = {k: m.group(1) for k, v in env.items() for m in [re.fullmatch(r"\$\{\{\s*needs\.([\w-]+)\.result\s*\}\}", str(v).strip())] if m}
    tests = [TEST_LINE.fullmatch(l.strip()) for l in str(st.get("run", "")).splitlines() if l.strip()]
    if set(st) != {"name", "env", "run"} or len(bound) != len(env) or not tests or not all(m and m.group(1) in bound for m in tests):
        V("selftest-shards", f"ci.yml:gate-selftests step {st.get('name', '?')!r} reads a self-test worker's result but is not only name, env and "
                             "`test \"$VAR\" = success || { echo \"::error::TEXT\"; exit 1; }` lines: it could pass a worker that did not succeed")
    else: tested |= {bound[m.group(1)] for m in tests}
for shard, w in workers.items():
    if w not in needs(gate): V("selftest-shards", f"ci.yml:gate-selftests does not need shard {shard}'s worker {w!r}")
    elif w not in tested: V("selftest-shards", f"ci.yml:gate-selftests has no step that tests shard {shard}'s worker {w!r} succeeded")
if set(WAIVE) - used: V("event-condition", f"waiver(s) {sorted(set(WAIVE) - used)} matched nothing — stale; remove or re-pin")
if bad: print(f"ci-tier: FAIL — {len(bad)} violation(s): {' '.join(sorted(set(bad)))}"); sys.exit(1)
print(f"ci-tier: OK — ci.yml jobs={len(ci)} (awk={os.environ['CT_AWK']}) required={counts['required']} worker={counts['worker']}; "
      f"{len(req)} required names, each produced once on pull_request+merge_group; {len(path)} jobs on required paths, no push-only condition, no continue-on-error; "
      f"ci-main only after exact-SHA queue success and a main-tip check; {len(writers)} writing job(s), allowlisted actions and inputs only; no secret but GITHUB_TOKEN")
PY
}
live() {
    local got want
    got=$(gh api repos/InauguralSystems/EigenScript/rulesets/17713865 --jq \
        '.rules[]|select(.type=="required_status_checks")|.parameters.required_status_checks[].context' 2>&1) && [ -n "$got" ] \
        || { echo "ci-tier --live: INSTRUMENT ERROR — cannot read the ruleset: $got"; return 2; }
    want=$(grep -vE '^(#|$)' "$REQ_FILE")
    local d; d=$(diff <(LC_ALL=C sort <<<"$want") <(LC_ALL=C sort <<<"$got") | sed -n 's/^< /  file only: /p; s/^> /  ruleset only: /p')
    [ -z "$d" ] && { echo "ci-tier --live: OK — the ruleset requires exactly the $(grep -c . <<<"$want") checks in the file"; return 0; }
    echo "$d"; echo "ci-tier --live: DRIFT — sync the ruleset from required-checks.txt"; return 1
}
dispatch_table() {
    local file="${1:-$WF_DIR/ci.yml}" label="${2:-current}"
    python3 "$ROOT/tools/ci_tier_conditions.py" "$file" "$label"
}
plant_macos() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    python3 - "$tmp/workflows" <<'PY'
from pathlib import Path
import sys
root = Path(sys.argv[1])
ci = root / "ci.yml"
ci.write_text(ci.read_text().replace("github.event_name == 'workflow_dispatch' && inputs.lanes == 'all'",
                                     "github.event_name != 'workflow_dispatch' || inputs.lanes == 'all'"))
nightly = root / "nightly.yml"
nightly.write_text(nightly.read_text().replace("needs.macos-arm64.result != 'success' || ", ""))
PY
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[dispatch-macos\]' "$out" || ! grep -q 'FAIL \[macos-nightly\]' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — macOS queue allocation or lost nightly failure went undetected"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — macOS queue allocation and lost nightly failure are rejected"
}

plant_merge_deferral() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    # Plant the exact regression this gate exists to prevent: the database
    # required check says "deferred" on PR *and merge_group*, while its suite
    # runs on push only.  The mutated copy must be rejected.
    python3 - "$tmp/workflows/ci.yml" <<'PY'
import re, sys
p = sys.argv[1]
s = open(p, encoding="utf-8").read()
a = s.index("\n  database:\n") + 1
b = re.compile(r"\n  [A-Za-z0-9_-]+:").search(s, a).start()   # the next job key
job = s[a:b]
job = job.replace("github.event_name == 'pull_request'", "github.event_name != 'push'")
job = job.replace("github.event_name != 'pull_request'", "github.event_name == 'push'")
open(p, "w", encoding="utf-8").write(s[:a] + job + s[b:])
PY
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'heavy-deferral' "$out" || ! grep -q 'event-condition' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — merge_group deferral plant was not rejected as heavy-deferral + event-condition"
        return 1
    fi
    # Give each suite a different wiring fault and require a diagnostic
    # naming that worker, independent of any other tier violation.
    sed -e '/^  database-worker:$/,/^  database:$/s/part: .*/part: [1\/3, 2\/3]/' \
        -e '/^  extensions-http:$/,/^  extensions-zlib:$/s/EIGS_SUITE_SHARD: .*/EIGS_SUITE_SHARD: 1\/3/' \
        "$WF_DIR/ci.yml" > "$tmp/workflows/ci.yml" || return 1
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    local worker
    for worker in database-worker extensions-http; do
        if [ "$rc" -ne 1 ] || ! grep -Fq "FAIL [suite-shards] ci.yml:$worker:" "$out"; then
            cat "$out"
            echo "ci-tier: SELFTEST FAIL — missing shard diagnostic for $worker"
            return 1
        fi
    done
    echo "ci-tier: SELFTEST OK — a heavy suite deferred on merge_group/push-only work is rejected"
}
plant_dispatch_contracts() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"

    # A misspelled choice must be rejected specifically as an input contract
    # violation, rather than producing a green run with no selected worker.
    sed 's/options: \[all, asan, tsan, fuzz, linux\]/options: [all, asna, tsan, fuzz, linux]/' \
        "$WF_DIR/ci.yml" > "$tmp/workflows/ci.yml"
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[dispatch-input\]' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — misspelled dispatch lane was not rejected as dispatch-input"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted misspelled dispatch lane is rejected loudly"

    # Every job, not a hand-maintained subset, owns a declaration.  This plant
    # models a newly-added heavy job whose author omitted that declaration.
    cp "$WF_DIR/ci.yml" "$tmp/workflows/ci.yml"
    cat >> "$tmp/workflows/ci.yml" <<'YAML'
  planted-heavy-worker:
    name: planted undeclared heavy worker
    runs-on: ubuntu-latest
    steps:
      - run: echo should-not-run
YAML
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[dispatch-declaration\].*planted-heavy-worker' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — undeclared heavy job was not rejected as dispatch-declaration"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted undeclared heavy job is rejected"
}
plant_unverified_ci_main() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    # Clean control is the live check run before self-tests. Plant the exact
    # dangerous variant: retag ci-main without requiring a successful queue
    # conclusion. It must fail specifically as [ci-main].
    sed 's/ and \.conclusion == "success"//' "$WF_DIR/ci.yml" > "$tmp/workflows/ci.yml"
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[ci-main\].*verify exact-SHA merge_group success' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — unverified ci-main retag was not rejected as ci-main"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted ci-main retag without verified queue success is rejected"
}
plant_push_comparison() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    # Clean control is the live check above. This required job's positive push
    # comparison is not the reviewed top-level `!= push` exclusion.
    python3 - "$tmp/workflows/ci.yml" <<'PY' || return 1
import re, sys
p = sys.argv[1]
s = open(p, encoding="utf-8").read()
a = s.index("\n  scope:\n") + 1
b = re.compile(r"\n  [A-Za-z0-9_-]+:").search(s, a).start()   # the next job key
job = s[a:b].replace("if: (github.event_name != 'push') && (true)", "if: github.event_name == 'push'", 1)
s = s[:a] + job + s[b:]
# #2777: the trailing newline of a job or step block scalar is literal
# text after the expression. Two adjacent templates also produce a string.
a = s.index("\n  spec-lean:\n") + 1
b = re.compile(r"\n  [A-Za-z0-9_-]+:").search(s, a).start()
job, n = re.subn(r"^    if: (.+)$", r"    if: |\n      ${{ \1 }}", s[a:b], flags=re.M)
assert n == 1 and job.count("    steps:\n") == 1, "spec-lean condition/steps moved"
job = job.replace("    steps:\n", """    steps:
      - name: block scalar
        if: |
          ${{ github.event_name == 'pull_request' }}
        run: 'true'
      - name: two templates
        if: ${{ true }}${{ false }}
        run: 'true'
      - name: whole template
        if: |-
          ${{ contains('it''s }} ${{', '}}') }}
        run: 'true'
""")
open(p, "w", encoding="utf-8").write(s[:a] + job + s[b:])
PY
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[event-condition\].*ci.yml:scope' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — push-only scope plant was not rejected as event-condition"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted required scope push comparison is rejected"
    local site
    for site in 'job' 'step 0 (block scalar)' 'step 1 (two templates)'; do
        if ! grep -qF "FAIL [event-condition] ci.yml:spec-lean $site:" "$out"; then
            cat "$out"
            echo "ci-tier: SELFTEST FAIL — spec-lean $site template was accepted"
            return 1
        fi
    done
    if grep -qF 'ci.yml:spec-lean step 2 (whole template)' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — a whole template with quoted delimiters was rejected"
        return 1
    fi
    rc=0
    bash "$0" --dispatch-table "$tmp/workflows/ci.yml" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -qF "ci.yml:spec-lean: job \`if:\`" "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — dispatch-table did not reject the spec-lean block scalar"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — job and step block scalars and adjacent templates are rejected; quoted delimiters pass"
}
plant_mutable_ci_main() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    sed 's/"$base@$digest"/"$base:ci-$SHA"/' "$WF_DIR/ci.yml" > "$tmp/workflows/ci.yml"
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[ci-main\].*base@digest' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — mutable ci-<sha> promotion was not rejected as ci-main"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted mutable ci-<sha> promotion is rejected"
}
plant_selftest_shards() {
    local tmp out rc name st
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    # #2580: each wiring fault the [selftest-shards] rule exists for, planted alone in a copy;
    # each must fail as [selftest-shards] with its own text (NAME.want). A plant of the shard
    # list edits a copy of tools/selftests.sh (NAME.selftests) and leaves ci.yml as it is.
    # Each plant requires its site to occur exactly once in the source workflow.
    python3 - "$WF_DIR" "$tmp" "${CI_TIER_SELFTESTS:-$ROOT/tools/selftests.sh}" <<'PY' || return 1
import os, re, shutil, sys
src, tmp, selftests = sys.argv[1:]
s = open(os.path.join(src, "ci.yml"), encoding="utf-8").read()
run = "        run: bash tools/selftests.sh --changed '${{ steps.select.outputs.base }}' --shard %s\n"
step = "      - if: steps.select.outputs.n != '0'\n        name: Self-tests for changed gates\n" + run
select = "      - name: Select self-tests for changed gates\n"
test = '          test "$%s" = success || {'
section = "        run: bash tools/section_plan.sh --skip-audit\n"   # a rows-worker step
precheck = "PRECHECK_BASE=$base PRECHECK_SELFTESTS=0 bash tools/precheck.sh"
ind = "\n" + (re.search(r"^( *)" + re.escape(precheck) + "$", s, re.M) or [None, ""])[1]   # its line's indent
KEY = re.compile(r"^  [A-Za-z0-9_-]+:", re.M)
def block_at(pos):
    """The block of the job whose key comes last before POS: from that key to the next two-space job key."""
    keys = [m for m in KEY.finditer(s) if m.start() <= pos] if pos >= 0 else []
    if not keys: return ""
    nxt = KEY.search(s, keys[-1].end())
    return s[keys[-1].start():nxt.start() if nxt else len(s)]
gate = block_at(s.find("\n  gate-selftests:\n") + 1 if "\n  gate-selftests:\n" in s else -1)
def worker(shard):
    """The key of the job that runs SHARD, and the aggregator's line that tests its result."""
    key = block_at(s.find(step % shard)).split(":", 1)[0].strip()
    var = re.search(r"^ +(\w+): \$\{\{ needs\." + re.escape(key) + r"\.result \}\}$", gate, re.M) if key else None
    at = s.find(test % var.group(1)) if var else -1
    return key, (var.group(1) if var else ""), (s[at:s.find("\n", at) + 1] if at >= 0 else "")
(plants_key, plants_var, plants_test), (rows_key, rows_var, rows_test) = worker("plants"), worker("rows")
def run_above_select(shard):
    old = block_at(s.find(step % shard))
    if old.count(step % shard) != 1 or old.count(select) != 1: return old, old
    new = old.replace(step % shard, "")
    return old, new.replace(select, step % shard + select)
def worker_insert(shard, after, extra):
    old = block_at(s.find(step % shard))
    if old.count(after) != 1: return old, old
    return old, old.replace(after, after + extra + "\n")
job_env, container = "\n    env:\n", "\n    container:\n"
guard = '          echo "$GITHUB_WORKSPACE/tools/cc-guard-bin" >> "$GITHUB_PATH"\n'
PLANTS = [  # name, old, new, the FAIL text it must produce
    ("unrun", run % "plants", run % "rows", "shard plants is run by 0 jobs"),
    ("budget-off", run % "rows", run.replace("\n", " || true\n") % "rows", "shard rows is run by 0 jobs"),
    ("duplicate-run", step % "rows", (step % "rows") * 2, "shard rows has 2 run steps in its worker, expected 1"),
    ("skipped-passes", plants_test, plants_test.replace(" || {", f' || test "${plants_var}" = skipped || {{', 1),
     "step 'Require self-test worker success' reads a self-test worker's result but is not only"),
    ("failed-passes", rows_test, "", f"has no step that tests shard rows's worker '{rows_key}' succeeded"),
    # A step that names the driver or precheck and is not a reviewed one; the FAIL quotes the line that names it.
    ("driver-compound", section, "        run: bash tools/selftests.sh --all; bash tools/selftests.sh --changed origin/main --list --shard rows\n",
     "(`bash tools/selftests.sh --all; bash tools/selftests.sh --changed origin/main --list --shard rows`)"),
    ("driver-continuation", section, "        run: |\n          bash tools/self\\\n          tests.sh --all --list\n",
     "(`bash tools/selftests.sh --all --list`)"),
    ("driver-quotes", section, "        run: bash tools/self$''t\"es\"ts.sh --list --all\n", "(`bash tools/selftests.sh --list --all`)"),
    ("driver-escape", section, "        run: cd tools && bash self\\tests.sh --all\n", "(`cd tools && bash selftests.sh --all`)"),
    ("driver-comment", section, "        run: |\n          # section accounting first \\\n          bash tools/selftests.sh --all\n",
     "(`# section accounting first bash tools/selftests.sh --all`)"),
    ("make-precheck", section, "        run: PRECHECK_SELFTESTS=0 make precheck PRECHECK_SELFTESTS=1\n",
     "(`PRECHECK_SELFTESTS=0 make precheck PRECHECK_SELFTESTS=1`)"),
    ("make-variable-precheck", section, "        env:\n          MAKE: make\n        run: $MAKE precheck\n",
     "(`make precheck`)"),
    # An edit of the reviewed precheck step: each no longer hashes to PRECHECK_PIN.
    ("precheck-selftests-dropped", precheck, "PRECHECK_BASE=$base bash tools/precheck.sh", "(`PRECHECK_BASE=$base bash tools/precheck.sh`)"),
    ("precheck-comment", precheck, f"# PRECHECK_SELFTESTS=0 \\{ind}PRECHECK_BASE=$base bash tools/precheck.sh",
     "(`# PRECHECK_SELFTESTS=0 PRECHECK_BASE=$base bash tools/precheck.sh`)"),
    ("precheck-escaped-backslash", precheck, f"PRECHECK_SELFTESTS=0 echo precheck next \\\\{ind}PRECHECK_BASE=$base bash tools/precheck.sh",
     "(`PRECHECK_SELFTESTS=0 echo precheck next PRECHECK_BASE=$base bash tools/precheck.sh`)"),
    ("precheck-trailing-comment", precheck, f"PRECHECK_SELFTESTS=0 echo precheck next # then precheck \\{ind}PRECHECK_BASE=$base bash tools/precheck.sh",
     "(`PRECHECK_SELFTESTS=0 echo precheck next # then precheck PRECHECK_BASE=$base bash tools/precheck.sh`)"),
    ("plants-run-above-select", *run_above_select("plants"), "shard plants's run step does not follow one `select` step"),
    ("rows-run-above-select", *run_above_select("rows"), "shard rows's run step does not follow one `select` step"),
    # #2770: a workflow override also violates [image-lock]. Require the worker's own diagnostic.
    ("workflow-env", "\nenv:\n", "\nenv:\n  BASH_ENV: tools/ci_bash_env.sh\n", f"{plants_key}: workflow env sets BASH_ENV"),
    ("job-env-file", *worker_insert("plants", job_env, "      BASH_ENV: tools/ci_bash_env.sh"),
     f"{plants_key}: job env sets BASH_ENV"),
    ("job-env-substitution", *worker_insert("rows", job_env, "      BASH_ENV: '$(echo tools/ci_bash_env.sh)'"),
     f"{rows_key}: job env sets BASH_ENV"),
    ("job-env-prefix", *worker_insert("rows", job_env, "      PythonPath: tools"),
     f"{rows_key}: job env sets PythonPath"),
    ("container-env", *worker_insert("plants", container, "      env:\n        BASH_ENV: tools/ci_bash_env.sh"),
     f"{plants_key}: container env sets BASH_ENV"),
    ("container-option", *worker_insert("plants", container, "      options: --env BASH_ENV=tools/ci_bash_env.sh"),
     f"{plants_key}: container options include --env"),
    ("container-short", *worker_insert("rows", container, "      options: --init -eBASH_ENV=tools/ci_bash_env.sh"),
     f"{rows_key}: container options include -e"),
    ("container-file", *worker_insert("rows", container, "      options: --env-file=settings"),
     f"{rows_key}: container options include --env-file"),
    ("container-expression", *worker_insert("rows", container, "      options: ${{ vars.EXTRA_OPTIONS }}"),
     f"{rows_key}: container options must be literal"),
    ("write-env", *worker_insert("rows", guard, '          echo "BASH_ENV=tools/ci_bash_env.sh" >> "$GITHUB_ENV"'),
     f"{rows_key}: unreviewed GITHUB_ENV"),
    ("write-path", *worker_insert("plants", guard, '          echo "$RUNNER_TEMP/b" >> "$GITHUB_PATH"'),
     f"{plants_key}: unreviewed GITHUB_PATH"),
]
for name, old, new, want in PLANTS:
    if not old or old == new or s.count(old) != 1:
        sys.exit(f"ci-tier: SELFTEST FAIL — plant {name}: its site moved ({s.count(old) if old else 0} matches)")
    shutil.copytree(src, os.path.join(tmp, name))
    open(os.path.join(tmp, name, "ci.yml"), "w", encoding="utf-8").write(s.replace(old, new))
    open(os.path.join(tmp, name + ".want"), "w", encoding="utf-8").write(want)
# A shard no worker runs: SHARD_NAMES gains one that is not already there, and ci.yml does not.
t = open(selftests, encoding="utf-8").read()
m = re.search(r"\nSHARD_NAMES = \((.*)\)\n", t)
if t.count("\nSHARD_NAMES = (") != 1 or not m: sys.exit("ci-tier: SELFTEST FAIL — plant third-shard: SHARD_NAMES moved")
third = "planted"
while third in re.findall(r"[\w-]+", m.group(1)): third += "-x"
shutil.copytree(src, os.path.join(tmp, "third-shard"))
open(os.path.join(tmp, "third-shard.selftests"), "w", encoding="utf-8").write(t.replace("\nSHARD_NAMES = (", f"\nSHARD_NAMES = ('{third}', "))
open(os.path.join(tmp, "third-shard.want"), "w", encoding="utf-8").write(f"shard {third} is run by 0 jobs")
PY
    for name in "$tmp"/*.want; do
        name=$(basename "$name" .want) rc=0 st="${CI_TIER_SELFTESTS:-$ROOT/tools/selftests.sh}"
        [ ! -f "$tmp/$name.selftests" ] || st="$tmp/$name.selftests"
        CI_TIER_WF_DIR="$tmp/$name" CI_TIER_SELFTESTS="$st" bash "$0" >"$out" 2>&1 || rc=$?
        if [ "$rc" -ne 1 ] || ! grep -F 'FAIL [selftest-shards]' "$out" | grep -qF -- "$(cat "$tmp/$name.want")"; then
            cat "$out"
            echo "ci-tier: SELFTEST FAIL — planted self-test wiring fault $name was not rejected as selftest-shards"
            return 1
        fi
        echo "ci-tier: SELFTEST OK — planted $name is rejected: $(grep -F 'FAIL [selftest-shards]' "$out" | grep -F -- "$(cat "$tmp/$name.want")" | head -1 | cut -c1-160)"
    done
    echo "ci-tier: SELFTEST OK — planted self-test wiring faults are rejected: $(ls "$tmp"/*.want | wc -l | tr -d ' ') plants"
}
# Exercise the actual aggregate shell with every other input green.
plant_sanitizer_build() (
    python3 - "$WF_DIR/ci.yml" <<'PY'
import subprocess, sys, yaml
jobs = yaml.safe_load(open(sys.argv[1]))["jobs"]
step, = [s for s in jobs["sanitizers"]["steps"] if s.get("name") == "Require complete sanitizer coverage"]
env = dict.fromkeys(step["env"], "success")
env["CODE"] = "true"
if step["env"].get("OBJECT_RESULT") != "${{ needs.sanitizer-objects.result }}":
    sys.exit("ci-tier: sanitizer build result disconnected")
for result in ("success", "failure", "skipped", "cancelled"):
    env["OBJECT_RESULT"] = result
    rc = subprocess.run(["bash", "-c", step["run"]], env=env).returncode
    if (rc == 0) != (result == "success"):
        sys.exit(f"ci-tier: wrong sanitizer verdict for object build {result}")
print("ci-tier: SELFTEST OK — sanitizer shards require successful object builds")
PY
)
plant_required_runs() (
    # #2766. Change one job at a time. No other rule, including [always],
    # can substitute for evidence that the required job would actually run.
    python3 - "$WF_DIR" "$0" <<'PY'
from pathlib import Path
import os, re, shutil, subprocess, sys, tempfile
src, checker = sys.argv[1:]
cancel = "(!cancelled())"
selector = "(github.event_name != 'workflow_dispatch'"
cases = [
    ("ci.yml", "sanitizers", cancel, "(!cancelled() && needs.sanitizers-core.result != 'failure')"),
    ("ci.yml", "database", cancel, "(!cancelled() && success())"),
    ("pages.yml", "playground", cancel, "(!cancelled() && needs.build.result == 'success')"),
    ("ci.yml", "release-matrix", selector, "(failure()) && " + selector),
    ("ci.yml", "tsan", cancel, "(!cancelled() && false)"),
    ("ci.yml", "gate-selftests", cancel, "(!cancelled() && needs.gate-selftests-plants.result != 'failure')"),
    ("ci.yml", "gate-selftests", cancel, "(!(!cancelled()))"),
    ("pages.yml", "playground", cancel, "true"),  # implicit success()
    ("ci.yml", "tsan", cancel, "(success() && always())"),
    ("ci.yml", "valgrind", selector, "(inputs.lanes == 'asan') && " + selector),
    ("ci.yml", "jit-differential", "needs.scope.outputs.code == 'true'", "needs.scope.outputs.code == 'false'"),
    ("codeql.yml", "analyze", None, "failure()"),
]
with tempfile.TemporaryDirectory() as tmp:
    workflows = Path(tmp) / "workflows"
    shutil.copytree(src, workflows)
    for wf, job, old, new in cases:
        file = workflows / wf
        original = file.read_text()
        start = original.index(f"\n  {job}:\n") + 1
        end = re.compile(r"^  [\w-]+:", re.M).search(original, start + 1)
        block = original[start:end.start() if end else None]
        lines = re.findall(r"^    if: (.*)$", block, re.M)
        if old is None and not lines:
            edited = block.replace(f"  {job}:\n", f"  {job}:\n    if: {new}\n", 1)
        elif old and len(lines) == 1 and lines[0].count(old) == 1:
            edited = block.replace("    if: " + lines[0], "    if: " + lines[0].replace(old, new), 1)
        else:
            sys.exit(f"ci-tier: SELFTEST FAIL — {wf}:{job} condition moved: {lines}")
        file.write_text(original[:start] + edited + original[start + len(block):])
        run = subprocess.run(["bash", checker], env=dict(os.environ, CI_TIER_WF_DIR=str(workflows)),
                             stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        errors = [line for line in run.stdout.splitlines() if line.startswith("FAIL ")]
        if run.returncode != 1 or len(errors) != 1 or not errors[0].startswith(f"FAIL [required-run] {wf}:{job} job:"):
            sys.exit(f"ci-tier: SELFTEST FAIL — expected only [required-run] at {wf}:{job} for {new}:\n{run.stdout}")
        file.write_text(original)
print(f"ci-tier: SELFTEST OK — {len(cases)} required job conditions each failed only as required-run at the expected job")
PY
)
plant_always_selftests() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    # #2713 calibration of [always]: one plant for each way to pass or fail the
    # witness rule. At job level: #2713's incumbent, the self-test job's
    # always(), must fail on the plant row's worker. The tsan aggregator's
    # !cancelled() spelled !CANCELLED() must still cover tsan-core. The other
    # plants are steps appended to werror-audit, each with its own `if:`; some
    # are unnamed and every third uses an action instead of a script. Each
    # plant that must fail has to produce exactly its own [always] line, of its
    # kind, and the planted copy no other FAIL line.
    python3 - "$tmp/workflows/ci.yml" "$tmp/want" "$tmp/summary" <<'PY' || { echo "ci-tier: SELFTEST FAIL — an [always] plant site moved (see the error above); re-anchor the plant in plant_always_selftests"; return 1; }
import json, re, sys, yaml
p, want_file, summary_file = sys.argv[1:]
s = open(p, encoding="utf-8").read()
def span(job):
    a = s.index(f"\n  {job}:\n") + 1
    m = re.compile(r"\n  [A-Za-z0-9_-]+:\n").search(s, a)
    return a, m.start() + 1 if m else len(s)
SITES = [  # (job, text, planted text, the line it must produce or None)
    ("gate-selftests-plants", "((!cancelled()) && ", "((always()) && ", "witness"),
    ("tsan", "((!cancelled()) && ", "((!CANCELLED()) && ", None),
]
for job, old, planted, _ in SITES:
    a, b = span(job)
    assert s.count(old, a, b) == 1, f"plant site moved: {job} {old!r}"
    s = s[:a] + s[a:b].replace(old, planted, 1) + s[b:]
X, Y = "needs.scope.outputs.code == 'true'", "matrix.cc == 'gcc'"
STEPS = [  # (the `if:` as YAML loads it, the line it must produce or None)
    ("ALWAYS()", "witness"),
    ("cancelled()", "witness"),
    ("!failure()", "witness"),
    ("!success() && matrix.x", "witness"),
    ("failure()", "witness"),
    ("success() || failure()", "witness"),
    (f"{X} || !cancelled()", "witness"),
    (f"!({X} && !cancelled())", "witness"),
    ("(!cancelled()) == false", "witness"),
    (f"{X} || {Y} && !cancelled()", "witness"),
    ("${{ !cancelled() }} ", "template"),
    ("!cancelled() && contains(matrix.x, '${{ always() }}')", "template"),
    (f"(!cancelled() && {X}", "unparsed"),
    ("!cancelled()", None),
    (f"({X} && ((!cancelled()) && {Y}))", None),
    (f"success() && {X}", None),
    (f"${{{{ !cancelled() && {X} }}}}", None),
    ("!cancelled() && failure()", None),
    ("!cancelled() && matrix.ratio > .5", None),
    ("!cancelled() && matrix.ratio > +1", None),
]
steps = yaml.safe_load(s)["jobs"]["werror-audit"]["steps"]
first, action = len(steps), next(st["uses"] for st in steps if "uses" in st)
def step(n, c):   # a named script, an unnamed script, an unnamed action, in turn
    body = [f"name: always plant {n}", 'run: "true"'] if n % 3 == 0 else ['run: "true"'] if n % 3 == 1 else [f"uses: {action}"]
    return f"\n      - if: {json.dumps(c)}\n" + "".join(f"        {x}\n" for x in body)
k = span("werror-audit")[1]   # werror-audit's steps: are its last key
s = s[:k] + "".join(step(n, c) for n, (c, _) in enumerate(STEPS)) + s[k:]
open(p, "w", encoding="utf-8").write(s)
got = [st.get("if") for st in yaml.safe_load(s)["jobs"]["werror-audit"]["steps"][first:]]
assert got == [c for c, _ in STEPS], f"plant site moved: the steps appended to werror-audit load as {got!r}"
want = [f"{job} job {line}" for job, _, _, line in SITES if line]
want += [f"werror-audit step {first + n} {line}" for n, (_, line) in enumerate(STEPS) if line]
open(want_file, "w", encoding="utf-8").write("".join(w + "\n" for w in sorted(want)))
lines = [line for *_, line in SITES] + [line for _, line in STEPS]
job_lines = [line for *_, line in SITES]
open(summary_file, "w", encoding="utf-8").write(
    f"{len(lines) - lines.count(None)} planted `if:`s are each rejected as always with their own line "
    f"({len(job_lines) - job_lines.count(None)} at job level): {lines.count('witness')} with no top-level !cancelled() or success(), "
    f"{lines.count('template')} with text outside one template, {lines.count('unparsed')} that does not parse; "
    f"{lines.count(None)} controls ({job_lines.count(None)} at job level) fail nothing")
PY
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    sed -nE -e 's/^FAIL \[always\] ci\.yml:([A-Za-z0-9_-]+) (job|step [0-9]+)[ :].*no top-level `&&` operand is .*/\1 \2 witness/p' \
        -e 's/^FAIL \[always\] ci\.yml:([A-Za-z0-9_-]+) (job|step [0-9]+)[ :].*has text outside one whole .*/\1 \2 template/p' \
        -e 's/^FAIL \[always\] ci\.yml:([A-Za-z0-9_-]+) (job|step [0-9]+)[ :].*does not parse .*/\1 \2 unparsed/p' "$out" \
        | LC_ALL=C sort > "$tmp/got"
    if [ "$rc" -ne 1 ] || ! diff -u "$tmp/want" "$tmp/got" \
        || [ "$(grep -c '^FAIL ' "$out")" -ne "$(wc -l < "$tmp/want")" ]; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — the [always] plants were not each rejected with their own line of their kind, or a control failed"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — $(cat "$tmp/summary")"
}
plant_always_scope() (
    local tmp out rc=0
    tmp=$(mktemp -d) || exit 1
    trap 'rm -rf "$tmp"' EXIT
    out="$tmp/out"
    cp -R "$WF_DIR" "$tmp/workflows" || exit 1
    python3 - "$ACTION_ROOT" "$tmp" <<'PY' || { echo "ci-tier: SELFTEST FAIL — could not plant the workflow and local action cases"; exit 1; }
from pathlib import Path
import os, shutil, sys, yaml
root, tmp = (Path(arg).resolve() for arg in sys.argv[1:])
actions = tmp / "actions"
# Keep all repository-local manifests available to callers in the copied workflows.
for path, dirs, files in os.walk(root):
    # TMPDIR may be in the checkout. Never copy the fixture into itself.
    dirs[:] = [d for d in dirs if d != ".git" and Path(path) / d != tmp]
    for name in {"action.yml", "action.yaml"}.intersection(files):
        src = Path(path) / name
        dest = actions / src.relative_to(root)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)

pages_path = tmp / "workflows/pages.yml"
pages = yaml.safe_load(pages_path.read_text())
jobs = pages["jobs"]
jobs["playground"]["if"] = "always()"
jobs["deploy"]["if"] = "(!failure())"
def plant_step(steps, name):
    i, step = next((i, s) for i, s in enumerate(steps) if s.get("name") == name)
    step["if"] = "Always()"
    return f"step {i} ({name})"

build = jobs["build"]["steps"]
want = ["pages.yml:playground job", "pages.yml:deploy job",
        "pages.yml:build " + plant_step(build, "Build WASM playground")]
build.append({"uses": "./tools/zz_action"})
pages_path.write_text(yaml.safe_dump(pages))
release = Path(".github/actions/release-build/action.yml")
caller = "ci.yml:release-dry-run-worker"
doc = yaml.safe_load((actions / release).read_text())
steps = doc["runs"]["steps"]
want.append(f"{caller} {release} " + plant_step(steps, "Run tests against the release binary"))
steps.append({"uses": "./.github/actions/zz_nested"})
(actions / release).write_text(yaml.safe_dump(doc))

for path, job in [(Path(".github/actions/zz_nested/action.yaml"), caller),
                  (Path("tools/zz_action/action.yml"), "pages.yml:build")]:
    steps = [{"name": "inner", "if": "(!failure())", "shell": "bash", "run": "true"}]
    want.append(f"{job} {path} step 0 (inner)")
    if path.suffix == ".yaml":
        steps.append({"uses": "./tools/zz_missing"})
        want.append(f"{job} {path} step 1 (./tools/zz_missing)")
    (actions / path.parent).mkdir(parents=True)
    (actions / path).write_text(yaml.safe_dump({"runs": {"using": "composite", "steps": steps}}))
# Both release callers must surface all three faults in the shared action.
want += [site.replace(caller, "ci.yml:release-macos-dispatch") for site in want if site.startswith(caller)]
(tmp / "want").write_text("".join(site + "\n" for site in sorted(want)))
PY
    CI_TIER_ACTION_ROOT="$tmp/actions" CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    sed -nE -e 's/^FAIL \[always\] (.*): `if:` names a status function but no top-level .*/\1/p' \
        -e 's/^FAIL \[always\] (.*): cannot read local action .*: missing action.yml or action.yaml$/\1/p' "$out" \
        | LC_ALL=C sort > "$tmp/got"
    if [ "$rc" -ne 1 ] || ! diff -u "$tmp/want" "$tmp/got" || [ "$(grep -c '^FAIL ' "$out")" -ne 10 ]; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — expected a rejection at each of the ten workflow and local action sites"
        exit 1
    fi
    echo "ci-tier: SELFTEST OK — 7 workflow and local action plants each failed at the expected site"
)
plant_pull_proof() {
    local tmp out rc fault rule
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    # #2385: an edited proof script (one attempt, no retry) must fail its pin...
    sed 's/for attempt in 1 2 3 4 5 6 7 8; do/for attempt in 1; do/' "$WF_DIR/ci.yml" > "$tmp/workflows/ci.yml"
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[image-pull\]' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — an edited pull proof was not rejected as image-pull"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted edit of the pinned pull proof is rejected"
    # ...and a dev-image job without the proof must fail as image-pull.
    python3 - "$WF_DIR/ci.yml" "$tmp/workflows/ci.yml" <<'PY'
import sys
s = open(sys.argv[1], encoding="utf-8").read()
a = s.index("      - name: Prove the pinned image pulls by digest\n")
b = s.index("\n      - ", a + 1)
open(sys.argv[2], "w", encoding="utf-8").write(s[:a] + s[b + 1:])
PY
    rc=0
    CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[image-pull\]' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — a dev-image job without the pull proof was not rejected as image-pull"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted removal of the pull proof is rejected"
    # #2776: one direct tag consumer, a resolver that rebuilds an image,
    # and a fork-only skip of the package comparison must each turn red.
    for fault in tag build fork; do
        python3 - "$WF_DIR/ci.yml" "$tmp/workflows/ci.yml" "$fault" <<'PLANT' || return 1
from pathlib import Path
import sys
source, dest, fault = sys.argv[1:]
text = Path(source).read_text()
old, new = {
    "tag": ("      image: ${{ needs.dev-image.outputs.image }}",
            "      image: ghcr.io/inauguralsystems/eigenscript-dev:ci-main"),
    "build": ("      - name: Read the committed dev image",
              "      - run: docker build -f .devcontainer/Dockerfile .\n      - name: Read the committed dev image"),
    "fork": ("      - name: Verify the installed package manifest",
             "      - name: Verify the installed package manifest\n        if: github.event.pull_request.head.repo.fork != true"),
}[fault]
assert old in text
Path(dest).write_text(text.replace(old, new, 1))
PLANT
        rc=0
        CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
        case "$fault" in tag) rule=image-tie ;; *) rule=image-lock ;; esac
        if [ "$rc" -ne 1 ] || ! grep -Fq "FAIL [$rule]" "$out"; then
            cat "$out"
            echo "ci-tier: SELFTEST FAIL — $fault was not rejected as $rule"
            return 1
        fi
    done
    echo "ci-tier: SELFTEST OK — tag, fresh build and fork manifest bypass each rejected"
}
case "${1:-}" in
    "") check ;;
    --selftest)
        check &&
            plant_macos &&
            plant_merge_deferral &&
            plant_dispatch_contracts &&
            plant_unverified_ci_main &&
            plant_push_comparison &&
            plant_mutable_ci_main &&
            plant_pull_proof &&
            plant_sanitizer_build &&
            plant_required_runs &&
            plant_always_selftests &&
            plant_always_scope &&
            plant_selftest_shards ;;
    --live) live ;;
    --dispatch-table) dispatch_table "${2:-}" "${3:-}" ;;
    *) echo "usage: $0 [--selftest | --live | --dispatch-table [workflow [label]]]" >&2; exit 2 ;;
esac
