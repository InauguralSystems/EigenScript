#!/bin/bash
# Required checks must be produced once, on pull_request and merge_group, and
# a required path must not run work only on push (#1264). A job skipped by its
# if: is a satisfied check. Missing PyYAML is exit 2, never a pass. --live
# diffs the ruleset read-only and is not run in CI.
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WF_DIR="${CI_TIER_WF_DIR:-$ROOT/.github/workflows}"
REQ_FILE="${CI_TIER_REQUIRED:-$ROOT/.github/required-checks.txt}"
check() {
    [ -f "$WF_DIR/ci.yml" ] && [ -f "$REQ_FILE" ] \
        || { echo "ci-tier: INSTRUMENT ERROR — ci.yml or required-checks.txt missing"; return 2; }
    CT_AWK=$(awk '/^jobs:/ {j=1; next} j && /^[^ #]/ {j=0}
                  j && /^  [A-Za-z0-9_-]+:[[:space:]]*(#.*)?$/ {n++} END {print n+0}' "$WF_DIR/ci.yml") \
    CT_GREP=$(grep -cvE '^(#|$)' "$REQ_FILE") CT_WF="$WF_DIR" CT_REQ="$REQ_FILE" \
    CT_SELFTESTS="${CI_TIER_SELFTESTS:-$ROOT/tools/selftests.sh}" python3 - <<'PY'
import ast, hashlib, itertools, os, re, shlex, subprocess, sys, tempfile; from fnmatch import fnmatchcase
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
    s = str(x).strip(); m = re.fullmatch(r"\$\{\{(.*)\}\}", s, re.S); return (m.group(1) if m else s).strip()
def needs(j): n = j.get("needs") or []; return [n] if isinstance(n, str) else list(n)
def after_failure(j):
    """The job still runs when a dependency failed or was skipped: its `if:` holds a
    status function. ci.yml's is `!cancelled()`; [always] rejects `always()` there (#2713)."""
    c = PUSH_ATOM.sub("_", cond(j.get("if", "")))
    return "always()" in c or re.search(r"!\s*cancelled\(\s*\)", c) is not None
G = r"github\s*(?:\.\s*{0}\b|\[\s*['\"]{0}['\"]\s*\])"
PR_ATOM = re.compile(G.format("event_name") + r"\s*[=!]=\s*['\"]pull_request['\"]|['\"]pull_request['\"]\s*[=!]=\s*" + G.format("event_name"), re.I)
PR_BODY = re.compile(G.format("event") + r"\s*(?:\.\s*pull_request\b|\[\s*['\"]pull_request['\"]\s*\])", re.I)
PUSH_ATOM = re.compile(G.format("event_name") + r"\s*[=!]=\s*['\"]push['\"]|['\"]push['\"]\s*[=!]=\s*" + G.format("event_name"), re.I)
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
# scope/detect re-reviewed for #2114 (a218536a): merge_group AND push both take
# code/spec from --all and `release` from their own candidate diff, so push and
# merge_group select identical lanes (#1264); an unknown verdict exits 1.
WAIVE = {("ci.yml", "scope", "detect"): "a218536a4442faff",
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
SELECT_PIN = "638bcecd440b96b6"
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
path = set()
for r in req:
    p = PROD.get(r, [])
    if len(p) != 1:
        V("unproduced" if not p else "ambiguous", f"required {r!r} has {len(p)} producing jobs {p} (0 never reports and blocks every merge)"); continue
    wf, jid = p[0]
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
        if expected not in cond(j.get("if", "")):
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
# These are deliberately expensive main-lane checks.  Their required jobs must
# report a real, successful check on a PR, but may do no more than print the
# canonical deferral.  Workers behind aggregators are skipped before runner
# allocation on PRs; the aggregator is what owns the required check name.
HEAVY = {"build-and-test-macos", "extensions", "database", "sanitizers",
         "valgrind", "tsan", "tsan-http", "bench"}
HEAVY_WORKERS = {"build-and-test-macos-worker", "extensions-http", "extensions-zlib",
                 "database-worker", "sanitizers-core", "tsan-core"}
if len(ci) != int(os.environ["CT_AWK"]) or not ci:
    V("vacuous", f"ci.yml: the loader sees {len(ci)} jobs, awk sees {os.environ['CT_AWK']}")
counts = {"required": 0, "worker": 0}
for jid, j in ci.items():
    if jid == "promote-main-image":
        continue                    # deliberately not a required merge check
    if all(n in REQ for n in NAMES[("ci.yml", jid)]): counts["required"] += 1; continue
    cons = [k for k, kj in ci.items() if jid in needs(kj)]
    if len(cons) == 1 and after_failure(ci[cons[0]]) and all(n in REQ for n in NAMES[("ci.yml", cons[0])]):
        counts["worker"] += 1; closure("ci.yml", jid, path); continue
    V("uncovered", f"ci.yml:{jid} {NAMES[('ci.yml', jid)]} is not required and not the worker of ONE required `if: !cancelled()` job — it can colour main without blocking the queue")
# [always]  #2713: `always()` also survives a cancel, so a superseded PR run's
#   90-minute self-test job kept running and held the concurrency group the new
#   head's run waited on. ci.yml uses `!cancelled()`, which runs after a failed
#   dependency and stops on a cancel. A job or step that truly must outlive a
#   cancel needs an exception here, with its reason; none does today.
for jid, j in ci.items():
    conds = [("job", j.get("if", ""))] + [(f"step {i} ({st.get('name', st.get('uses', '?'))})", st.get("if", ""))
                                          for i, st in enumerate(j.get("steps") or []) if isinstance(st, dict)]
    for where, c in conds:
        if re.search(r"\balways\s*\(", str(c)):
            V("always", f"ci.yml:{jid} {where}: `if:` uses always(), which survives a cancel (#2713); use `!cancelled()`")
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
# workflow_dispatch runs every non-PR path of ci.yml from ANY ref (#1787), so the
# writes are checked by what they do, not pinned by their text:
# [ci-main]  dev-image may write only immutable ci-<sha> tags. The sole push job
#   must verify a successful ci.yml merge_group run for the exact SHA, check that
#   SHA is still main's tip, and only then retag ci-<sha> as ci-main.
# [writer-actions]  a job that can write uses only allowlisted actions (compared
#   without @ref) with the inputs vetted for each (no outputs:, cache-to: only type=gha),
#   no ./ or docker:// actions, and no script but that tag step and the pinned,
#   reviewed scripts below.
# [image-pull]  #2385: dev-image proves its push pulls, by digest, after the push and
#   before any container job starts; the reviewed step is pinned by PULL_PIN.
# [secrets]  ci.yml reads no secret but GITHUB_TOKEN, so only permissions: can write.
def writes(p): return p == "write-all" or (isinstance(p, dict) and "write" in p.values())
INPUTS = {"actions/checkout": set(), "actions/upload-artifact": {"name", "path", "if-no-files-found", "retention-days"}, "docker/setup-buildx-action": set(), "docker/login-action": {"registry", "username", "password"},
          "docker/build-push-action": {"context", "file", "platforms", "push", "tags", "cache-from", "cache-to"}}
EVENTS = ("push", "pull_request", "merge_group", "workflow_dispatch")
REFS = ("refs/heads/main", "refs/heads/a-branch", "refs/pull/1/merge", "refs/heads/gh-readonly-queue/main/pr-1-0123abc")
def env_value(v, fork):
    """A tag-step env value, or None when the matrix cannot evaluate it."""
    known = {"github.repository_owner": "Owner", "github.event.pull_request.head.repo.fork==true": "true" if fork else "false"}
    out = str(v)
    for x in exprs(out):
        if re.sub(r"\s+", "", x) not in known: return None
        out = out.replace("${{" + x + "}}", known[re.sub(r"\s+", "", x)])
    return out
def ci_main(jid, j, tag):
    """Run the tag step across the matrix; returns how many runs it judged."""
    where = f"ci.yml:{jid} step {tag.get('id')!r}"
    if DOCS["ci.yml"].get("defaults") or j.get("defaults") or "shell" in tag or "working-directory" in tag:
        V("ci-main", f"{where}: a custom shell or directory (defaults:, shell:, working-directory:) can change what the step computes; the matrix runs it under bash -e in the checkout"); return 0
    envs = {}   # workflow < job < step, as the runner merges them
    for scope, d in (("workflow", W["ci.yml"][2]), ("job", j.get("env") or {}), ("step", tag.get("env") or {})):
        bad_env = [k for k in d if re.match(r"(PATH|BASH_ENV|ENV|SHELLOPTS|BASHOPTS)$|GITHUB_|GIT_|BASH_FUNC_|LD_", str(k), re.I)]
        if bad_env: V("ci-main", f"{where}: {scope} env sets {bad_env}, which can change what the step or its git computes"); return 0
        envs.update(d)
    script = str(tag.get("run", ""))
    odd = sorted({x.strip() for x in exprs(script)} - {"github.sha"})
    if odd or any(env_value(v, False) is None for v in envs.values()):
        V("ci-main", f"{where}: uses an expression the matrix cannot evaluate ({odd or 'in its workflow, job or step env'})"); return 0
    runs = 0
    with tempfile.TemporaryDirectory() as t:
        with open(os.path.join(t, "git"), "w") as f:   # a git that answers only `ls-remote origin refs/heads/main`
            f.write('#!/bin/sh\n[ "$*" = "ls-remote origin refs/heads/main" ] || { echo "unexpected git $*" >&2; exit 97; }\n'
                    '[ -n "$TIP" ] || exit 128\nprintf "%s\\trefs/heads/main\\n" "$TIP"\n')
        os.chmod(os.path.join(t, "git"), 0o755)
        cases = [(e, r, tip, False) for e in EVENTS for r in REFS for tip in (True, False, None)]
        cases += [("pull_request", r, True, True) for r in REFS]                 # fork pull requests
        for ev, ref, tip, fork in cases:
            sha, out = "1" * 40, os.path.join(t, "out")
            open(out, "w").close()
            env = {"PATH": t + ":" + os.environ["PATH"], "HOME": t, "GITHUB_EVENT_NAME": ev, "GITHUB_REF": ref,
                   "GITHUB_SHA": sha, "GITHUB_OUTPUT": out, "TIP": {True: sha, False: "2" * 40, None: ""}[tip],
                   **{str(k): env_value(v, fork) for k, v in envs.items()}}
            p = subprocess.run(["bash", "-e", "-c", re.sub(r"\$\{\{\s*github\.sha\s*\}\}", sha, script)], env=env,
                               stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, timeout=20)
            runs += 1
            text = open(out).read()   # output names are case-insensitive; build-push-action strips quotes
            tags = [x.strip().strip("\"'") for line in text.split("\n") if line[:5].lower() == "tags=" for x in line[5:].split(",")]
            has = any(x.endswith(":ci-main") for x in tags)
            want = False             # ci-main is moved only by promote-main-image
            what = f"event={ev} ref={ref} tip={'?' if tip is None else tip}{' fork' if fork else ''}"
            if re.search(r"^tags<<", text, re.M | re.I):
                V("ci-main", f"{where} writes tags as a multi-line output for {what}, which the matrix does not read; write one tags=<comma list> line")
            elif p.returncode != 0 and not (tip is None and ev == "push" and ref == "refs/heads/main"):
                V("ci-main", f"{where} failed for {what}: {p.stderr.strip()[-200:]}")
            elif has != want:
                V("ci-main", f"{where} {'pushes' if has else 'does not push'} ci-main for {what}; ci-main is main's: only a push to refs/heads/main at main's tip may move it")
    return runs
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
PULL_STEP, PULL_PIN = "Prove the pushed image pulls by digest", "2215c4278747d56b"
def step_pin(st): return hashlib.sha256(yaml.safe_dump(st, sort_keys=True).encode()).hexdigest()[:16]
writers, judged = [], 0
for jid, j in ci.items():
    if not writes(j["permissions"] if "permissions" in j else PERMS["ci.yml"]): continue
    writers.append(jid)
    if "uses" in j: V("writer-actions", f"ci.yml:{jid} can write and calls a reusable workflow ({j['uses']}) this check cannot vet")
    steps = [st for st in j.get("steps") or [] if isinstance(st, dict)]
    push = [st for st in steps if re.sub(r"@[^@]*$", "", str(st.get("uses", ""))).lower() == "docker/build-push-action"]
    tag_ids = {m.group(1) for st in push for m in [re.fullmatch(r"\$\{\{\s*steps\.([\w-]+)\.outputs\.tags\s*\}\}", str((st.get("with") or {}).get("tags", "")).strip())] if m}
    if len(tag_ids) != len(push) or len(tag_ids) > 1:
        V("ci-main", f"ci.yml:{jid}: each image push must take its tags from one step (`tags: ${{{{ steps.<id>.outputs.tags }}}}`), the step the matrix runs")
    tag = next((st for st in steps if st.get("id") in tag_ids), None)
    if jid == "dev-image":
        pulls = [i for i, st in enumerate(steps) if st.get("name") == PULL_STEP]
        pushed = [i for i, st in enumerate(steps) if st in push]
        if len(pulls) != 1 or len(pushed) != 1 or pulls[0] < pushed[0]:
            V("image-pull", f"ci.yml:dev-image must run one {PULL_STEP!r} step after its one image push; found it at step(s) {pulls}, the push at {pushed} (#2385)")
    for i, st in enumerate(steps):
        u = str(st.get("uses", "")).strip(); ident = re.sub(r"@[^@]*$", "", u).lower(); w = st.get("with") or {}
        if u and (u.startswith(("./", "docker://")) or ident not in INPUTS):
            V("writer-actions", f"ci.yml:{jid} step {i} uses {u!r}: a job that can write uses only {sorted(INPUTS)} (any @ref), no ./ or docker:// action")
        elif u and (set(map(str, w)) - INPUTS[ident] or any(not l.strip().startswith("type=gha") for l in str(w.get("cache-to", "type=gha")).splitlines() if l.strip())):
            V("writer-actions", f"ci.yml:{jid} step {i} gives {ident} {sorted(map(str, w))}: in a job that can write, an action takes only the inputs vetted for it "
                                f"({sorted(INPUTS[ident])}, cache-to: only type=gha); outputs: or a registry cache can push any name")
        elif "run" in st and jid == "dev-image" and st.get("name") == PULL_STEP:
            if step_pin(st) != PULL_PIN:
                V("writer-actions", f"ci.yml:dev-image step {i} ({PULL_STEP}) reviewed script changed (now {step_pin(st)}); review it, then re-pin PULL_PIN")
        elif "run" in st and st is not tag and not (jid == "promote-main-image" and st in promote_runs) and not (
                jid == "dev-image" and st.get("name") == "Record dev image digest" and
                str(st.get("run", "")).strip() == "printf '%s\\n' \"$DIGEST\" > dev-image-digest.txt"):
            V("writer-actions", f"ci.yml:{jid} step {i} ({st.get('name', '?')}) runs a script in a job that can write; only the tag step may, because the matrix runs it")
    if tag is not None: judged += ci_main(jid, j, tag)
if judged == 0: V("ci-main", "no immutable image push in ci.yml took its tags from a step the matrix could run")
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
#   gate-selftests' needs: and Require lines and its docs rows (docs/CI.md, "When the job budget
#   fails"), and no edit here. For each shard:
#   - one job runs it, from a step that is exactly SHARD_RUN, after that job's one `select` step, which
#     is the reviewed selection (SELECT_PIN) of that shard: above it, steps.select.outputs.n is null, so
#     the run step is skipped and the job succeeds without its rows;
#   - every other step's run script is read as the shell reads it, as far as commands() goes:
#     backslash-newlines joined, quotes removed, and split at newlines, ;, &, &&, ||, |, ( and ). A
#     command names the driver if a word of it (assignment values and -c strings included) contains
#     selftests.sh, and is refused outside those two pinned steps. A command names precheck if a word
#     contains precheck.sh or it runs make or gmake with a precheck target; it sets PRECHECK_SELFTESTS=0
#     in its own prefix and holds no other PRECHECK_SELFTESTS word (a make command-line variable
#     overrides the environment), else precheck runs every selected row, unsharded. A script that names
#     either and does not tokenize, or quotes or escapes an operator character (shlex gives `';'` and
#     `\;` the operator's token), is refused as unreadable. What is not read, review holds: a name built
#     from a variable or a substitution, a script file that runs the driver or precheck, a row's own
#     command run directly, the run step's environment (a BASH_ENV in the workflow's, the job's or its
#     container's env:, or written to $GITHUB_ENV, and a $GITHUB_PATH entry: #2770), and another step's
#     edit to the tree. No rule refuses a GITHUB_* name in an env::
#     the runner sets GITHUB_ACTIONS=true for every process it starts, the docker client included,
#     passes it into a container step as a bare `-e KEY`, and rewrites GITHUB_EVENT_NAME from the github
#     context before each run step (actions/runner 34c96b71: ProcessInvoker.cs:282, StepHost.cs:211-216,
#     ScriptHandler.cs:290-297), so such a name cannot reach the budget;
#   - no defaults: can swap the shell a worker or gate-selftests runs in.
#   The required gate-selftests needs each worker, and its job-level if: is exactly AGGREGATOR_IF, as a
#   worker's run step is exactly SHARD_RUN: a test of a worker's result there, or any status function
#   but !cancelled(), could skip the aggregator, and a skipped required check is a success. A new shard
#   leaves it as it is. A step of it that reads a worker's result holds only name, env bound to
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
AGGREGATOR_IF = ("(github.event_name != 'push') && ((!cancelled()) && (github.event_name != 'workflow_dispatch' || "
                 "inputs.lanes == 'all' || inputs.lanes == 'linux'))")
TEST_LINE = re.compile(r'test "\$(\w+)" = success \|\| \{ echo "::error::[^"$`\\]*\$\1\b[^"$`\\]*"; exit 1; \}')
OPERATOR, REDIRECT = re.compile(r"[();<>|&\n]+"), re.compile(r"[<>]+&?|&>>?|>\|")
MAKE_PRECHECK = re.compile(r"(?<![\w.-])g?make(?![\w.-]).*(?<![\w.-])precheck(?![\w.-])", re.S)
RESERVED = {"!", "{", "}", "if", "then", "elif", "else", "do", "while", "until", "time"}
def names_driver(t): return "selftests.sh" in t
def names_precheck(t): return "precheck.sh" in t or MAKE_PRECHECK.search(t) is not None
# A quoted or escaped operator character (`';'`, `\;`) comes out of shlex as the same token as the
# operator, so a script that has one cannot be split as the shell splits it.
QUOTED_OPERATOR = re.compile(r"(['\"])[();<>|&\n]+\1|\\[();<>|&]")
def commands(script):
    """A run script's commands, each a list of words, as far as the shell reads them; a string, why it
    cannot be read, if it does not tokenize or quotes or escapes an operator character. A punctuation
    token is a separator unless it is a redirection."""
    s = re.sub(r"\$(?:\(MAKE\)|\{MAKE\}|MAKE\b)", "make", script.replace("\\\n", ""))
    s = "\n".join(l for l in s.split("\n") if not l.lstrip().startswith("#"))
    quoted = QUOTED_OPERATOR.search(s)
    if quoted: return f"it quotes or escapes an operator character ({quoted.group(0)!r}), which its words cannot tell from an operator"
    lex = shlex.shlex(s, posix=True, punctuation_chars="();<>|&\n")
    lex.whitespace, lex.whitespace_split, lex.commenters = " \t\r", True, ""
    try: tokens = list(lex)
    except ValueError: return "it does not tokenize (an unclosed quote?)"
    out = [[]]
    for t in tokens:
        if OPERATOR.fullmatch(t) and not REDIRECT.fullmatch(t): out.append([])
        else: out[-1].append(t)
    return [c for c in out if c]
def prefix(words):
    """The NAME=value words a command starts with, after any reserved word."""
    words, env = list(words), {}
    while words and words[0] in RESERVED: words.pop(0)
    for w in words:
        m = re.fullmatch(r"([A-Za-z_]\w*)=(.*)", w, re.S)
        if not m: break
        env[m.group(1)] = m.group(2)
    return env
workers, gate, tested = {}, ci.get("gate-selftests") or {}, set()
for shard in shard_names(os.environ["CT_SELFTESTS"]):
    want = dict(SHARD_RUN, run=SHARD_RUN["run"] % shard)
    found = [jid for jid, j in ci.items() if want in (j.get("steps") or [])]
    if len(found) != 1:
        V("selftest-shards", f"ci.yml: shard {shard} is run by {len(found)} jobs {found}, not 1, from a step that is exactly {want}"); continue
    workers[shard] = w = found[0]
    steps = ci[w].get("steps") or []
    select = [i for i, st in enumerate(steps) if isinstance(st, dict) and st.get("id") == "select"]
    if len(select) != 1 or select[0] > steps.index(want) or select_pin(steps[select[0]]) != (SELECT_PIN, shard):
        V("selftest-shards", f"ci.yml:{w}: shard {shard}'s run step does not follow one `select` step that is the reviewed "
                             f"selection of shard {shard}: without it, steps.select.outputs.n is null and the rows are skipped")
if len(set(workers.values())) != len(workers): V("selftest-shards", f"ci.yml: the shards share a worker {workers}, so they run one after the other")
for jid, j in ci.items():
    mine = [s for s, w in workers.items() if w == jid]
    for st in j.get("steps") or []:
        if not isinstance(st, dict) or mine and (st == dict(SHARD_RUN, run=SHARD_RUN["run"] % mine[0]) or
                                                 st.get("id") == "select" and select_pin(st) == (SELECT_PIN, mine[0])): continue
        script = str(st.get("run", ""))
        cmds = commands(script)
        if isinstance(cmds, str):
            if names_driver(script) or names_precheck(script):
                V("selftest-shards", f"ci.yml:{jid} step {st.get('name', '?')!r}: its run script names the driver or precheck and "
                                     f"cannot be read: {cmds}")
            continue
        for words in cmds:
            text = " ".join(words)
            if names_driver(text):
                V("selftest-shards", f"ci.yml:{jid}: `{text}` runs the driver outside a worker's pinned select and run steps, "
                                     "so it can run or list rows outside its one shard")
            if names_precheck(text) and prefix(words).get("PRECHECK_SELFTESTS") != "0":
                V("selftest-shards", f"ci.yml:{jid}: `{text}` runs precheck without PRECHECK_SELFTESTS=0 in its own prefix, "
                                     "so precheck runs every selected row, outside any shard")
            elif names_precheck(text) and sum("PRECHECK_SELFTESTS" in w for w in words) != 1:
                V("selftest-shards", f"ci.yml:{jid}: `{text}` runs precheck with a second PRECHECK_SELFTESTS word, which can "
                                     "override its prefix (a make command-line variable does), so precheck can run every selected row")
if DOCS["ci.yml"].get("defaults") or any(ci.get(w, {}).get("defaults") for w in [*workers.values(), "gate-selftests"]):
    V("selftest-shards", "ci.yml: a defaults: block could change the shell a self-test worker or gate-selftests runs in")
if gate.get("if") != AGGREGATOR_IF:
    V("selftest-shards", f"ci.yml:gate-selftests: its job-level if: is not exactly the reviewed condition {AGGREGATOR_IF!r}: "
                         "it could skip the required check for some worker result, and a skipped required check is a success; "
                         "review it, then re-pin AGGREGATOR_IF")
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
      f"ci-main only after exact-SHA queue success and a main-tip check ({judged} immutable-tag matrix runs); {len(writers)} writing job(s), allowlisted actions and inputs only; no secret but GITHUB_TOKEN")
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
    python3 - "$file" "$label" <<'PY'
import sys, yaml
path, label = sys.argv[1:]
doc = yaml.safe_load(open(path, encoding="utf-8"))
jobs = doc.get("jobs") or {}
if not jobs:
    raise SystemExit("dispatch-table: workflow has no jobs")
on = doc.get("on", doc.get(True)) or {}
dispatch = (on.get("workflow_dispatch") or {}) if isinstance(on, dict) else {}
inputs = dispatch.get("inputs") or {}
choices = ((inputs.get("lanes") or {}).get("options") or ["default"])
def cond(job):
    value = str(job.get("if", ""))
    return value[3:-2].strip() if value.startswith("${{") and value.endswith("}}") else value
def selected(event, lane=None):
    out = []
    for jid, job in jobs.items():
        c = cond(job)
        if event == "push" and "github.event_name != 'push'" in c:
            continue
        if event != "push" and "github.event_name == 'push'" in c:
            continue
        if event == "pull_request" and "github.event_name != 'pull_request'" in c:
            continue
        if event == "workflow_dispatch" and lane not in (None, "default", "all"):
            declared = str((job.get("env") or {}).get("CI_DISPATCH_LANES", "")).split(",")
            if lane not in declared:
                continue
        out.append(jid)
    return out
print(f"| workflow | event / lane | jobs selected | derived job ids |")
print("|---|---|---:|---|")
for event in ("push", "pull_request", "merge_group"):
    picked = selected(event)
    print(f"| {label} | {event} | {len(picked)} | {', '.join(picked)} |")
for lane in choices:
    picked = selected("workflow_dispatch", lane)
    print(f"| {label} | workflow_dispatch / {lane} | {len(picked)} | {', '.join(picked)} |")
PY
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
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'heavy-deferral' "$out" || ! grep -q 'event-condition' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — merge_group deferral plant was not rejected as heavy-deferral + event-condition"
        return 1
    fi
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
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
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
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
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
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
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
    python3 - "$tmp/workflows/ci.yml" <<'PY'
import re, sys
p = sys.argv[1]
s = open(p, encoding="utf-8").read()
a = s.index("\n  scope:\n") + 1
b = re.compile(r"\n  [A-Za-z0-9_-]+:").search(s, a).start()   # the next job key
job = s[a:b].replace("if: (github.event_name != 'push') && (true)", "if: github.event_name == 'push'", 1)
open(p, "w", encoding="utf-8").write(s[:a] + job + s[b:])
PY
    rc=0
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[event-condition\].*ci.yml:scope' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — push-only scope plant was not rejected as event-condition"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted required scope push comparison is rejected"
}
plant_mutable_ci_main() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    sed 's/"$base@$digest"/"$base:ci-$SHA"/' "$WF_DIR/ci.yml" > "$tmp/workflows/ci.yml"
    rc=0
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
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
    # Every site is found in the file, never by a neighbour's name, so a new shard (its worker
    # job anywhere, its SHARDS and SHARD_NAMES entries) moves none of them.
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
KEY = re.compile(r"^  [A-Za-z0-9_-]+:", re.M)
def block_at(pos):
    """The block of the job whose key comes last before POS: from that key to the next two-space job key."""
    keys = [m for m in KEY.finditer(s) if m.start() <= pos] if pos >= 0 else []
    if not keys: return ""
    nxt = KEY.search(s, keys[-1].end())
    return s[keys[-1].start():nxt.start() if nxt else len(s)]
gate = block_at(s.find("\n  gate-selftests:\n") + 1 if "\n  gate-selftests:\n" in s else -1)
gate_if = (re.search(r"^    if: .*\n", gate, re.M) or [""])[0]   # the aggregator's job-level if:
def gate_if_plant(new_if): return gate, (gate.replace(gate_if, new_if, 1) if gate_if else gate)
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
PLANTS = [  # name, old, new, the FAIL text it must produce
    ("unrun", run % "plants", run % "rows", "shard plants is run by 0 jobs"),
    ("budget-off", run % "rows", run.replace("\n", " || true\n") % "rows", "shard rows is run by 0 jobs"),
    ("skipped-passes", plants_test, plants_test.replace(" || {", f' || test "${plants_var}" = skipped || {{', 1),
     "step 'Require self-test worker success' reads a self-test worker's result but is not only"),
    ("failed-passes", rows_test, "", f"has no step that tests shard rows's worker '{rows_key}' succeeded"),
    ("gate-if-needs", *gate_if_plant(gate_if.replace("(!cancelled())", f"(!cancelled()) && needs.{plants_key}.result != 'failure'", 1)),
     "gate-selftests: its job-level if: is not exactly the reviewed condition"),
    ("gate-if-not-not", *gate_if_plant(gate_if.replace("(!cancelled())", "(!(!cancelled()))", 1)),
     "gate-selftests: its job-level if: is not exactly the reviewed condition"),   # the same as cancelled()
    ("compound-line", section, "        run: bash tools/selftests.sh --all; bash tools/selftests.sh --changed origin/main --list --shard rows\n",
     "`bash tools/selftests.sh --all` runs the driver outside"),
    ("continuation", section, "        run: |\n          bash tools/self\\\n          tests.sh --all --list\n",
     "`bash tools/selftests.sh --all --list` runs the driver outside"),
    ("respelled-path", section, "        run: bash tools//selftests.sh --all\n", "`bash tools//selftests.sh --all` runs the driver outside"),
    ("tools-basename", section, "        run: cd tools && bash selftests.sh --all\n", "`bash selftests.sh --all` runs the driver outside"),
    ("unreadable", section, "        run: bash tools/selftests.sh --all 'x\n", "names the driver or precheck and cannot be read: it does not tokenize"),
    ("quoted-operator", section, "        run: PRECHECK_SELFTESTS=0 make precheck ';' PRECHECK_SELFTESTS=1\n",
     "names the driver or precheck and cannot be read: it quotes or escapes an operator character"),
    ("precheck-selftests-dropped", precheck, "PRECHECK_BASE=$base bash tools/precheck.sh",
     "`PRECHECK_BASE=$base bash tools/precheck.sh` runs precheck without PRECHECK_SELFTESTS=0"),
    ("precheck-selftests-on", precheck, "PRECHECK_BASE=$base PRECHECK_SELFTESTS=1 bash tools/precheck.sh",
     "`PRECHECK_BASE=$base PRECHECK_SELFTESTS=1 bash tools/precheck.sh` runs precheck without PRECHECK_SELFTESTS=0"),
    ("single-ampersand", precheck, "PRECHECK_SELFTESTS=0 true & PRECHECK_BASE=${base} bash tools/precheck.sh",
     "`PRECHECK_BASE=${base} bash tools/precheck.sh` runs precheck without PRECHECK_SELFTESTS=0"),
    ("make-override", precheck, "PRECHECK_SELFTESTS=0 make precheck PRECHECK_SELFTESTS=1",
     "`PRECHECK_SELFTESTS=0 make precheck PRECHECK_SELFTESTS=1` runs precheck with a second PRECHECK_SELFTESTS word"),
    ("plants-run-above-select", *run_above_select("plants"), "shard plants's run step does not follow one `select` step"),
    ("rows-run-above-select", *run_above_select("rows"), "shard rows's run step does not follow one `select` step"),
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
        CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/$name" CI_TIER_SELFTESTS="$st" bash "$0" >"$out" 2>&1 || rc=$?
        if [ "$rc" -ne 1 ] || ! grep -F 'FAIL [selftest-shards]' "$out" | grep -qF -- "$(cat "$tmp/$name.want")"; then
            cat "$out"
            echo "ci-tier: SELFTEST FAIL — planted self-test wiring fault $name was not rejected as selftest-shards"
            return 1
        fi
        echo "ci-tier: SELFTEST OK — planted $name is rejected: $(grep -F 'FAIL [selftest-shards]' "$out" | grep -F -- "$(cat "$tmp/$name.want")" | head -1 | cut -c1-160)"
    done
    echo "ci-tier: SELFTEST OK — planted self-test wiring faults are rejected: $(ls "$tmp"/*.want | wc -l | tr -d ' ') plants"
}
plant_always_selftests() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    # #2713's incumbent: the self-test job's always(), which a cancel cannot stop.
    python3 - "$tmp/workflows/ci.yml" <<'PY'
import re, sys
p = sys.argv[1]
s = open(p, encoding="utf-8").read()
a = s.index("\n  gate-selftests:\n") + 1
b = re.compile(r"\n  [A-Za-z0-9_-]+:").search(s, a).start()   # the next job key
job = s[a:b].replace("((!cancelled()) && ", "((always()) && ", 1)
assert job != s[a:b], "plant site moved"
open(p, "w", encoding="utf-8").write(s[:a] + job + s[b:])
PY
    rc=0
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[always\] ci.yml:gate-selftests job' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — a job-level always() was not rejected as always"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted job-level always() on the self-test job is rejected"
}
plant_pull_proof() {
    local tmp out rc
    tmp=$(mktemp -d); out="$tmp/out"
    trap 'rm -rf "$tmp"' RETURN
    cp -R "$WF_DIR" "$tmp/workflows"
    # #2385: an edited proof script (one attempt, no retry) must fail its pin...
    sed 's/for attempt in 1 2 3 4 5 6 7 8; do/for attempt in 1; do/' "$WF_DIR/ci.yml" > "$tmp/workflows/ci.yml"
    rc=0
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[writer-actions\] ci.yml:dev-image .*reviewed script changed' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — an edited pull proof was not rejected as writer-actions"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted edit of the pinned pull proof is rejected"
    # ...and a dev-image job without the proof must fail as image-pull.
    python3 - "$WF_DIR/ci.yml" "$tmp/workflows/ci.yml" <<'PY'
import sys
s = open(sys.argv[1], encoding="utf-8").read()
a = s.index("      - name: Prove the pushed image pulls by digest\n")
b = s.index("\n\n", a)
open(sys.argv[2], "w", encoding="utf-8").write(s[:a] + s[b + 2:])
PY
    rc=0
    CI_TIER_PLANT=1 CI_TIER_WF_DIR="$tmp/workflows" bash "$0" >"$out" 2>&1 || rc=$?
    if [ "$rc" -ne 1 ] || ! grep -q 'FAIL \[image-pull\]' "$out"; then
        cat "$out"
        echo "ci-tier: SELFTEST FAIL — a dev-image job without the pull proof was not rejected as image-pull"
        return 1
    fi
    echo "ci-tier: SELFTEST OK — planted removal of the pull proof is rejected"
}
case "${1:-}" in
    "") check && { [ "${CI_TIER_PLANT:-0}" = 1 ] || { plant_merge_deferral && plant_dispatch_contracts && plant_unverified_ci_main && plant_push_comparison && plant_mutable_ci_main && plant_always_selftests && plant_pull_proof; }; } ;;
    # The [selftest-shards] plants run as a tools/selftests.txt row, when ci.yml, this script or
    # tools/selftests.sh changes, and nightly (PRINCIPLES 5), not on every call.
    --selftest) check && plant_selftest_shards ;;
    --live) live ;;
    --dispatch-table) dispatch_table "${2:-}" "${3:-}" ;;
    *) echo "usage: $0 [--selftest | --live | --dispatch-table [workflow [label]]]" >&2; exit 2 ;;
esac
