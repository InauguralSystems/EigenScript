#!/bin/bash
# Child-script exit status is discarded by a command substitution unless
# run_all_tests.sh's bash() wrapper records it (#988). A launcher in front of
# bash execs the real binary and the section goes back to marker-only. The
# invocation count is floored: growth is free, a drop is a review. Zero is red.
set -u
cd "$(dirname "$0")/.." || exit 1
if [ "${1:-}" = "--selftest" ]; then
    # The capture-status rule (#2322) through this script itself, on a scratch
    # copy of the runner and its fragments, one planted fragment per case.
    # Every inner run uses "$BASH", the bash running this selftest, so
    # `bash32 tools/child_exit_check.sh --selftest` measures bash 3.2.
    ST=$(mktemp -d "${TMPDIR:-/tmp}/eigs_capture_selftest.XXXXXX") || exit 2
    trap 'rm -rf "$ST"' EXIT
    mkdir -p "$ST/tests/sections" && cp tests/run_all_tests.sh tests/golden_lib.sh tests/child_skips.txt "$ST/tests/" \
        && cp tests/sections/*.sh "$ST/tests/sections/" || { echo "INSTRUMENT ERROR: scratch runner"; exit 2; }
    SELF="$PWD/tools/child_exit_check.sh"; P=0; F=0
    echo "capture-status selftest: inner runs under $BASH ($BASH_VERSION)"
    frag() { printf '%s\n' "$@" > "$ST/tests/sections/zz-capture-plant.sh"; }
    run() { OUT=$(RUNNER="$ST/tests/run_all_tests.sh" "$BASH" "${1:-$SELF}" 2>&1); RC=$?; }
    want() {   # want <label> <rc> <fixed string expected in the output>...
        local label="$1" rc="$2" miss=""; shift 2
        for w in "$@"; do grep -qF -- "$w" <<< "$OUT" || miss="$miss [$w]"; done
        if [ "$RC" -eq "$rc" ] && [ -z "$miss" ]; then echo "  PASS: $label"; P=$((P + 1))
        else echo "  FAIL: $label (rc=$RC, want $rc; missing:$miss)"; printf '%s\n' "$OUT" | sed 's/^/      /' | tail -12; F=$((F + 1)); fi
    }
    PLANT='PLANT=$(./eigenscript ../tests/test_equality.eigs 2>&1)'
    rm -f "$ST/tests/sections/zz-capture-plant.sh"; run
    want "control: the tree as it is passes, every capture reading its status" 0 "refused=0" "PASS: child-exit accounting present"
    grep -qE '^capture-status: examined=[1-9][0-9]* ' <<< "$OUT" || { echo "  FAIL: control examined no capture"; F=$((F + 1)); }
    frag 'echo "[zzcap] plant"' "$PLANT"; run
    want "plant: an unread capture of ./eigenscript is refused" 1 "refused=1" "zz-capture-plant.sh:2 (UNREAD) $PLANT"
    frag 'echo "[zzcap] read forms"' 'A=$(./eigenscript x.eigs 2>&1); A_RC=$?' 'B=$("$EIGS" x.eigs 2>&1) || B_RC=$?' \
         'C=$($EIGS_BIN x.eigs 2>&1)' '# the status, next statement' 'C_RC=$?' \
         'D=$(cd /tmp && $EIGS_TMO ./eigenscript x.eigs \' '    2>&1); D_RC=$?' \
         'E=$( (ulimit -v 60000; timeout 30 ./eigenscript x.eigs) 2>&1 ); E_RC=$?'
    run
    want "controls: '; rc=\$?', '|| rc=\$?', the next statement, a continued line and a subshell are reads" 0 "refused=0"
    # #2789: literal shell programs use their own status rules. These are
    # lint inputs only, so neither taskset nor stdbuf has to be installed.
    cat > "$ST/tests/sections/zz-capture-plant.sh" <<'EOF'
A=$(taskset -c 0 ./eigenscript x.eigs)
B=$(bash -c './eigenscript x.eigs')
C=$(stdbuf -o L env FOO=1 "$EIGS" x.eigs)
D=$(eval -- './eigenscript x.eigs')
E=$(taskset 1 /bin/bash -c -- './eigenscript x.eigs | cat'); rc=$?
F=$(sh -c './eigenscript x.eigs; echo done'); rc=$?
G=$(env timeout -k 1 30 bash -c 'exec "$EIGS" x.eigs')
H=$(timeout "$LIMIT" setarch -R env DEBUG=1 "$EIGS" x.eigs)
EOF
    run
    want "refused: taskset, bash -c, stdbuf, eval, a pipe, a trailing command and nested launchers" 1 "refused=8" \
         '(UNREAD) A=$(taskset' '(UNREAD) B=$(bash' '(UNREAD) C=$(stdbuf' '(UNREAD) D=$(eval' \
         '(PIPED) E=$(taskset' '(MASKED) F=$(sh' '(UNREAD) G=$(env' '(UNREAD) H=$(timeout'
    cat > "$ST/tests/sections/zz-capture-plant.sh" <<'EOF'
A=$(taskset --cpu-list 0 ./eigenscript x.eigs); rc=$?
B=$(bash -c './eigenscript x.eigs'); rc=$?
C=$(bash -c 'echo ./eigenscript')
D=$(command -v ./eigenscript)
E=$(env FOO=1 timeout 10 echo ./eigenscript)
F=$(stdbuf -oL printf '%s' ./eigenscript)
G=$(bash -c 'echo ok' ./eigenscript)
EOF
    run
    want "controls: read launcher statuses, lookups and arguments naming the binary" 0 "refused=0"
    frag 'check "status" "$(rc_ok "$rc" "$text" && echo ok)" "ok"' \
         'echo "$(echo "$(rc_expect 1 "$rc" "$text")")"'
    printf '%s\n' 'A=$(rc_ok "$rc" "$text")' >> "$ST/tests/golden_lib.sh"
    run
    want "plant: tally updates inside substitutions are refused in fragments and golden helpers" 1 \
         "zz-capture-plant.sh:1: rc_ok" "zz-capture-plant.sh:2: rc_expect" "golden_lib.sh:" "leak tally"
    cp tests/golden_lib.sh "$ST/tests/" || exit 2
    frag 'echo "[zzcap] refused shapes"' 'MY_BIN="$PWD/eigenscript"' 'D=$(env FOO=1 "$EIGS" x.eigs 2>&1)' \
         'E=$($EIGS_TMO ./eigenscript x.eigs 2>&1)' 'F=$("$MY_BIN" x.eigs 2>&1)' \
         'G=$(./eigenscript x.eigs 2>&1 | grep -c y); G_RC=$?' 'H=$(./eigenscript x.eigs 2>&1)' 'echo "$H"' 'H_RC=$?' \
         'lf() {' '    local L=$(./eigenscript x.eigs 2>&1); L_RC=$?' '}' \
         'M=$(./eigenscript x.eigs 2>&1; echo done); M_RC=$?' 'check "x" "$(./eigenscript y.eigs)"; R_RC=$?'
    run
    want "refused: env, a launcher, an alias, a pipe, a late \$?, local, a trailing command, an argument" 1 "refused=8" \
         '(UNREAD) D=$(env' '(UNREAD) E=$(' '(UNREAD) F=$("$MY_BIN"' '(PIPED) G=$(' '(UNREAD) H=$(' \
         '(MASKED) local L=$(' '(MASKED) M=$(' '(UNREAD) check "x"'
    frag 'echo "[zzcap] plant"' "$PLANT"
    OUT=$(CAPTURE_STATUS_ALLOW_SELFTEST='PLANT|a reviewed reason' RUNNER="$ST/tests/run_all_tests.sh" "$BASH" "$SELF" 2>&1); RC=$?
    want "allowlist: an exemption by name with a reason passes" 0 "allowlisted=1 refused=0"
    OUT=$(CAPTURE_STATUS_ALLOW_SELFTEST='PLANT|' RUNNER="$ST/tests/run_all_tests.sh" "$BASH" "$SELF" 2>&1); RC=$?
    want "allowlist: an exemption without a reason is refused" 1 "'PLANT' has no reason"
    rm -f "$ST/tests/sections/zz-capture-plant.sh"
    OUT=$(CAPTURE_STATUS_ALLOW_SELFTEST='PLANT|a reviewed reason' RUNNER="$ST/tests/run_all_tests.sh" "$BASH" "$SELF" 2>&1); RC=$?
    want "allowlist: an entry that names no refused capture is stale" 1 "exempts 'PLANT', which names no refused capture"
    # Gutted: the refusal deleted from a copy of this script; the plant must
    # come back green, or the plant is not measuring the rule. The copy lives
    # outside the tree, so its `cd` is pointed back at the tree.
    frag 'echo "[zzcap] plant"' "$PLANT"
    ROOT_Q=$(pwd); GUT='fail "a capture'' runs the binary under test'   # split: this line must survive
    grep -vF "$GUT" "$SELF" \
        | sed "s|^cd \"\$(dirname \"\$0\")/..\" \|\| exit 1\$|cd \"$ROOT_Q\" \|\| exit 1|" > "$ST/gutted.sh"
    if [ "$(grep -cF "$GUT" "$ST/gutted.sh")" -ne 0 ] || [ "$(grep -cF "$GUT" "$SELF")" -ne 1 ] \
       || ! grep -qxF "cd \"$ROOT_Q\" || exit 1" "$ST/gutted.sh"; then
        echo "  FAIL: gutted: could not remove the refusal or re-root the copy -- harness bug"; F=$((F + 1))
    else
        run "$ST/gutted.sh"
        want "gutted: without the refusal the plant passes (the rule is the witness)" 0 "PASS: child-exit accounting present" "refused=1"
    fi
    echo "capture-status selftest: $P passed, $F failed"
    [ "$F" -eq 0 ]; exit $?
fi
RUNNER="${RUNNER:-tests/run_all_tests.sh}"
RUNNER_SOURCE="$RUNNER"
RUNNER_TEXT=$(mktemp "${TMPDIR:-/tmp}/eigs_child_runner.XXXXXX") || exit 2
trap 'rm -f "$RUNNER_TEXT"' EXIT
"$BASH" tools/runner_text.sh "$RUNNER" > "$RUNNER_TEXT" || exit 2
RUNNER="$RUNNER_TEXT"
CHILD_SITES_FLOOR="${CHILD_SITES_FLOOR:-86}"
fail() { echo "GATE ERROR: $*" >&2; RC=1; }
RC=0
runner_code() { sed 's/[[:space:]]*#.*$//' "$RUNNER"; }
if ! grep -qE '^bash\(\)[[:space:]]*\{' <<< "$(runner_code)"; then
    fail "$RUNNER does not define the bash() accounting wrapper — every child's exit status is discarded again"
fi
if ! grep -qF 'CHILD_LEDGER"' "$RUNNER"; then
    fail "$RUNNER no longer appends to CHILD_LEDGER — the end-of-suite roster cannot fire"
fi
if ! grep -qF 'without completing — section verdict is not trustworthy (#988)' "$RUNNER"; then
    fail "$RUNNER no longer emits the synthetic FAIL: marker — sections go back to deciding on markers alone"
fi
if ! grep -qF '[99p] Child-script exit-status ledger' "$RUNNER"; then
    fail "$RUNNER no longer runs the [99p] ledger section — nonzero children would be recorded and never reported"
fi
CHILD_SITES=$(runner_code | grep -cE '(^|[^a-zA-Z_])bash[[:space:]]+("?\$(TESTS_DIR|\{TESTS_DIR\})"?[^|;)]*\.sh|"[^"]*\.sh")')
if [ "$CHILD_SITES" -lt "$CHILD_SITES_FLOOR" ]; then
    fail "$CHILD_SITES child-script invocation sites found, below the floor of $CHILD_SITES_FLOOR — a child test was removed, or a site was reformatted out of this matcher's reach; lower CHILD_SITES_FLOOR in the same commit if deliberate"
fi
BADWORD=$(runner_code | awk '
    {
        line = $0
        gsub(/\$\(/, "\n", line)
        gsub(/[();`]|&&|\|\||\|/, "\n", line)
        n = split(line, seg, "\n")
        for (i = 1; i <= n; i++) {
            s = seg[i]
            if (s !~ /\.sh/) continue
            sub(/^[[:space:]]+/, "", s)
            while (s ~ /^(if|then|elif|else|do|while|until|!)[[:space:]]+/)
                sub(/^(if|then|elif|else|do|while|until|!)[[:space:]]+/, "", s)
            while (s ~ /^[A-Za-z_][A-Za-z0-9_]*=("[^"]*"|'"'"'[^'"'"']*'"'"'|[^[:space:]]*)[[:space:]]+/)
                sub(/^[A-Za-z_][A-Za-z0-9_]*=("[^"]*"|'"'"'[^'"'"']*'"'"'|[^[:space:]]*)[[:space:]]+/, "", s)
            first = s; sub(/[[:space:]].*$/, "", first)
            if (first == "bash" || first == "command") continue
            if (first ~ /^(sh|dash|zsh|ksh|\/bin\/sh|\/bin\/bash|\/usr\/bin\/bash|\/usr\/bin\/sh)$/) {
                printf "%d:%s\n", NR, $0
                continue
            }
            if (s ~ /(^|[[:space:]])bash[[:space:]]/) {
                printf "%d:%s\n", NR, $0
                continue
            }
        }
    }' || true)
if [ -n "$BADWORD" ]; then
    fail "child script(s) reached through something other than the bash() wrapper (bash must be the COMMAND WORD — a launcher in front of it execs the real binary and leaves the mechanism entirely):"
    printf '%s\n' "$BADWORD" | sed 's/^/    /' >&2
fi
CMD_BASH=$(runner_code | grep -cE '(^|[^a-zA-Z_])command[[:space:]]+bash' || true)
if [ "$CMD_BASH" -ne 3 ]; then
    fail "expected exactly 3 'command bash' (the wrapper's own call-throughs), found $CMD_BASH — an extra one bypasses accounting"
fi
if grep -qF 'CHILD_NO_MARKERS' <<< "$(runner_code)"; then
    fail "$RUNNER reintroduced the zero-check waiver list retired in #2314"
fi
ENV_RUNTIME_CHILDREN_FLOOR="${ENV_RUNTIME_CHILDREN_FLOOR:-8}"   # a floor (#1264): the binding covers new ones
if ! grep -qE '^EIGS="\$PWD/\$\{EIGS_BIN#\./\}"$' "$RUNNER"; then
    fail "$RUNNER no longer binds EIGS to \$EIGS_BIN — every child that resolves \${EIGS:-...} now measures whatever the environment says (#1188)"
elif ! grep -qE '^export EIGS$' "$RUNNER"; then
    fail "$RUNNER binds EIGS but does not export it — the binding reaches no child (#1188)"
fi
ENV_RUNTIME_CHILDREN=$(grep -lE '^[[:space:]]*EIGS=.?\$\{EIGS:-' tests/test_*.sh 2>/dev/null | grep -c . || true)
if [ "${ENV_RUNTIME_CHILDREN:-0}" -eq 0 ]; then
    fail "found ZERO children resolving \${EIGS:-...} — the scan for them is broken, not the tree (§121)"
elif [ "$ENV_RUNTIME_CHILDREN" -lt "$ENV_RUNTIME_CHILDREN_FLOOR" ]; then
    fail "$ENV_RUNTIME_CHILDREN child test(s) take their runtime from the environment, below the floor of $ENV_RUNTIME_CHILDREN_FLOOR — a child lost its \${EIGS:-...} default; lower the floor if deliberate"
fi
# ---- #2322: a capture that runs the binary under test reads its status -----
# `X=$(./eigenscript ...)` keeps the program's output and drops its exit
# status, so a run that printed the right answer and then hit a sanitizer
# report or a crash scored PASS. The rule (decided on #2322): the status of
# such a capture is taken on the same line (`; rc=$?`, `|| rc=$?`) or as the
# next statement (`rc=$?`); everything else is refused, and a legacy line is
# exempted only by its variable's name with a reason (CAPTURE_STATUS_ALLOW
# below, empty today).
# Refused kinds: UNREAD (nothing takes the status, or the capture is an
# argument of another command), PIPED (the binary feeds a later pipeline
# stage, whose status `$?` would read), MASKED (another command follows it in
# the substitution, `local`/`export` hides it, or it sits in a nested one).
#   The scan reads the runner, section fragments and golden_lib.sh
# with the shared shell tokenizer, tools/_shell_tokens.py, not a new lexer.
# "The binary" is ./eigenscript, a path ending /eigenscript, $EIGS_BIN, $EIGS,
# and every NAME assigned one of those (SH821_BIN="$PWD/eigenscript"); it
# runs when it is a command word. #2789 uses a closed list of launchers:
# tools/_shell_wrappers.py's WRAPPERS, gtimeout, taskset (mask or CPU list),
# setarch -R, the three suite helpers below, and literal bash/sh/dash -c or
# eval programs. Only the command operand counts. Other launchers, array
# dispatch, arbitrary function bodies and computed programs are out of scope.
CAPTURE_SITES_FLOOR="${CAPTURE_SITES_FLOOR:-200}"
# The reviewed exemptions: NAME|reason, one per line. An entry without a
# reason, or one that names no refused capture (stale), fails. The --selftest
# substitutes its own list through CAPTURE_STATUS_ALLOW_SELFTEST.
CAPTURE_STATUS_ALLOW=''
[ -n "${CAPTURE_STATUS_ALLOW_SELFTEST+set}" ] && CAPTURE_STATUS_ALLOW=$CAPTURE_STATUS_ALLOW_SELFTEST
capture_status_py() {
cat <<'PY'
import os, re, sys
from pathlib import Path
sys.path.insert(0, os.path.abspath("tools"))
import _shell_tokens as ST
from _shell_wrappers import WRAPPERS, WrapperArguments

BIN_VALUE = re.compile(r'(^|/)eigenscript"?$|\$\{EIGS_BIN#\./\}"?$|basename "?\$\{?EIGS_BIN\}?"?\)"?$')
MASKERS = {"local", "export", "declare", "readonly", "typeset"}
STATUS = re.compile(r"[A-Za-z_][A-Za-z0-9_]*=\$\?$")
VAR = re.compile(r"\$\{?([A-Za-z_][A-Za-z0-9_]*)\}?$")

files = []
for path in sys.argv[1:]:
    with open(path, encoding="utf-8", errors="surrogateescape") as fh:
        text = fh.read()
    files.append((path, text.split("\n"), ST.tokenize_file(text, path)))

# #2318: enumerate literal bash child calls, including substitutions, with
# the relay in the same section. The marker scan deliberately includes
# fixtures and consumers, recorded as reject. The wrapper also catches
# computed markers in test_*.sh at run time.
def child_calls(tokens, line=None):
    for cmd in ST.simple_commands(tokens):
        if any(t.role == "command" and ST.unquote(t.text) == "bash" for t in cmd):
            for t in cmd:
                arg = ST.unquote(t.text)
                if t.role == "argument" and arg.endswith(".sh"):
                    yield line or t.line, arg
                    break
    for t in tokens:
        for body in t.subst:
            yield from child_calls(ST.tokenize(body), line or t.line)

def skip_audit():
    policy = Path(sys.argv[1]).with_name("child_skips.txt")
    modes = {}
    for i, row in enumerate(policy.read_text().splitlines(), 1):
        if not row or row.startswith("#"):
            continue
        name, mode, why = row.split("|")
        if name in modes or mode not in ("route", "partial", "reject") or not why.strip():
            sys.exit(f"{policy}:{i}: duplicate child, invalid mode or missing reason")
        modes[name] = mode
    found = set()
    sites = 0
    for path, lines, toks in files:
        headers = [i for i, s in enumerate(lines, 1) if s.startswith('echo "[')]
        relays = {t.line for t in toks if t.role == "command" and t.text == "section_skip"}
        for line, arg in child_calls(toks):
            script = Path(re.sub(r'^\$\{?TESTS_DIR\}?/|^\.\./tests/', 'tests/', arg))
            sites += 1
            # The readiness shell wrapper execs the Python producer directly.
            source = script.with_name("http_readiness.py") if script.name == "test_http_readiness.sh" else script
            if not any("SKIP:" in s and not s.lstrip().startswith("#") for s in source.read_text().splitlines()):
                continue
            name = script.name
            if name not in modes:
                sys.exit(f"{path}:{line}: {name} has no skip policy in {policy}")
            found.add(name)
            end = next((h for h in headers if h > line), len(lines) + 1)
            if modes[name] == "route" and not any(line < r < end for r in relays):
                sys.exit(f"{path}:{line}: {name} needs section_skip in this section")
            print(f"child-skip: {path}:{line} {name} {modes[name]}")
    if sites < 140 or len(found) < 25:
        sys.exit(f"skip audit below floor: child sites={sites}/140 with skips={len(found)}/25")
    if set(modes) - found:
        sys.exit(f"{policy}: stale child skip policies {sorted(set(modes) - found)}")
    print(f"child-skip: sites={sites} children with skip references={len(found)}")

skip_audit()

def var(u):
    m = VAR.match(u)
    return m.group(1) if m else None

alias = {"EIGS_BIN", "EIGS"}
for _ in range(2):   # an alias of an alias
    for _, _, toks in files:
        for t in toks:
            nv = t.kind == "word" and ST.assignment_split(t.text)
            if nv and (BIN_VALUE.search(nv[1]) or var(ST.unquote(nv[1])) in alias):
                alias.add(nv[0])

def is_bin(w):
    if ST.assignment_split(w):
        return False
    u = ST.unquote(w)
    return u == "./eigenscript" or u.endswith("/eigenscript") or var(u) in alias

def commands(toks):
    """[(words, op)]: each simple command and the operator or newline that
    ends it ('' at the end). Redirection targets are not its words."""
    out, cur = [], []
    for t in toks:
        if t.kind == "word" and t.role not in ("target", "delimiter"):
            cur.append(t)
        elif t.kind in ("op", "newline"):
            out.append((cur, t.text))
            cur = []
    out.append((cur, ""))
    return out

def command_runs(words, depth, loc):
    """Follow literal command operands, never arbitrary arguments. A literal
    shell program has its own pipeline and trailing-command rules, but its
    last status still reaches this substitution via the shell or eval."""
    i = next((i for i, w in enumerate(words) if w.role == "command"), len(words))
    while i < len(words):
        raw = words[i].text
        word = ST.unquote(raw)
        i += 1
        if is_bin(raw):
            return ["LAST"]
        if ST.may_vanish(raw):   # e.g. $EIGS_TMO
            continue
        if word in ("obs_tmo", "gfx_headless_run", "suite_program_run"):
            i += 1   # timeout or test file
            continue
        name = os.path.basename(word)
        if name == "gtimeout":
            name = "timeout"
        if name in WRAPPERS:
            prefix = WrapperArguments(name)
            while i < len(words):
                arg = words[i].text
                if not prefix.consume(ST.unquote(arg)):
                    # env "$@" NAME=value ./eigenscript: the list can vanish.
                    if is_bin(arg) or not ST.may_vanish(arg):
                        break
                i += 1
            continue
        if (name == "setarch" and i < len(words)
                and ST.unquote(words[i].text) in ("-R", "--addr-no-randomize")):
            i += 1
            continue
        if name == "taskset":
            if i < len(words) and ST.unquote(words[i].text) in ("-c", "--cpu-list"):
                i += 1
            if i < len(words) and ST.unquote(words[i].text) == "--":
                i += 1
            if i == len(words) or ST.unquote(words[i].text).startswith("-"):
                return []   # e.g. -p queries an existing process
            i += 1          # affinity mask or CPU list
            continue
        if name in ("bash", "sh", "dash") and i < len(words) and ST.unquote(words[i].text) == "-c":
            i += 1
        elif word != "eval":
            return []
        if i < len(words) and ST.unquote(words[i].text) == "--":
            i += 1
        # eval joins every operand. For -c, later words set $0, $1, ...
        program = words[i:] if word == "eval" else words[i:i + 1]
        expansions = []
        source = " ".join(ST.unquote(w.text, expansions) for w in program)
        return [] if expansions else scan_body(source, depth, loc)
    return []

def scan_body(body, depth, loc):
    """One kind per run of the binary in a substitution body: LAST when the
    substitution's status is the binary's (depth 1, last command)."""
    try:
        toks = ST.tokenize(body)
    except ST.ShellLexError:
        return ["UNLEXABLE"]
    kinds = []
    for t in toks:
        if t.role == "command" and ST.unquote(t.text) in ("rc_ok", "rc_expect"):
            print("LOST_TALLY", loc + ":", ST.unquote(t.text))
        for b in t.subst:
            kinds += [k if k == "UNLEXABLE" else "MASKED" for k in scan_body(b, depth + 1, loc)]
    cmds = commands(toks)
    for i, (words, op) in enumerate(cmds):
        for kind in command_runs(words, depth, loc):
            if kind != "LAST":
                kinds.append(kind)
            elif depth > 1:
                kinds.append("MASKED")
            elif op in ("|", "|&"):
                kinds.append("PIPED")
            elif op == "&" or any(ws and [w.text for w in ws] != ["}"] for ws, _ in cmds[i + 1:]):
                kinds.append("MASKED")
            else:
                kinds.append("LAST")
    return kinds

examined = 0
for path, lines, toks in files:
    groups, cur = [], []
    for t in toks:
        if t.kind == "newline":
            if cur:
                groups.append(cur)
            cur = []
        else:
            cur.append(t)
    if cur:
        groups.append(cur)
    for gi, g in enumerate(groups):
        cmds = commands(g)
        for ci, (words, op) in enumerate(cmds):
            for wi, w in enumerate(words):
                for b in w.subst:
                    for k in scan_body(b, 1, "%s:%d" % (path, w.line)):
                        examined += 1
                        name = (ST.assignment_split(w.text) or ("-",))[0]
                        if k == "LAST":
                            k = "UNREAD"
                            after = [ws for ws, _ in cmds[ci + 1:]]
                            if words[0].role == "command" and ST.unquote(words[0].text) in MASKERS:
                                k = "MASKED"
                            elif all(x.role == "assignment" for x in words) and wi == len(words) - 1:
                                if op in (";", "||") and after and after[0] and STATUS.match(after[0][0].text):
                                    k = "READ"
                                elif (op in ("", ";") and not any(after) and gi + 1 < len(groups)
                                      and STATUS.match(groups[gi + 1][0].text)):
                                    k = "READ"
                        print(k, "%s:%d" % (path, w.line), name, lines[w.line - 1].strip()[:160])
        # Substitutions outside command words (redirection, arithmetic, case
        # pattern) have no status to take at all.
        for t in g:
            if t.kind in ("redir", "arith", "pattern") or t.role in ("target", "delimiter"):
                for b in t.subst:
                    for k in scan_body(b, 1, "%s:%d" % (path, t.line)):
                        examined += 1
                        print("UNLEXABLE" if k == "UNLEXABLE" else "UNREAD", "%s:%d" % (path, t.line), "-",
                              lines[t.line - 1].strip()[:160])
print("EXAMINED", examined)
PY
}
CAPTURE_CODE=$(capture_status_py)
RUNNER_DIR=$(dirname "$RUNNER_SOURCE")
CAPTURE_SCAN=$(python3 -I -u -c "$CAPTURE_CODE" "$RUNNER_SOURCE" "$RUNNER_DIR"/sections/*.sh "$RUNNER_DIR/golden_lib.sh" 2>&1)
CAPTURE_SCAN_RC=$?
CAPTURE_EXAMINED=$(sed -n 's/^EXAMINED \([0-9][0-9]*\)$/\1/p' <<< "$CAPTURE_SCAN")
if [ "$CAPTURE_SCAN_RC" -ne 0 ] || [ -z "$CAPTURE_EXAMINED" ]; then
    fail "the capture-status scan did not run (rc=$CAPTURE_SCAN_RC):"
    printf '%s\n' "$CAPTURE_SCAN" | tail -5 | sed 's/^/    /' >&2
    CAPTURE_SCAN=""; CAPTURE_EXAMINED=0
fi
# These helpers increment LEAKED in the calling shell. A substitution
# discards the increment even when its caller checks the return status.
LOST_TALLY=$(sed -n 's/^LOST_TALLY //p' <<< "$CAPTURE_SCAN")
if [ -n "$LOST_TALLY" ]; then
    fail "a command substitution discards the leak tally (#2791); call the helper in the parent shell:"
    printf '%s\n' "$LOST_TALLY" >&2
fi
CAPTURE_READ=$(grep -c '^READ ' <<< "$CAPTURE_SCAN")
CAPTURE_REFUSED=""; CAPTURE_ALLOWED=0
while read -r kind loc var text; do
    case "$kind" in UNREAD|PIPED|MASKED|UNLEXABLE) ;; *) continue ;; esac
    if [ "$kind" != UNLEXABLE ] && [ "$var" != - ] && grep -q "^$var|" <<< "$CAPTURE_STATUS_ALLOW"; then
        CAPTURE_ALLOWED=$((CAPTURE_ALLOWED + 1)); continue
    fi
    CAPTURE_REFUSED="$CAPTURE_REFUSED$loc ($kind) $text
"
done <<< "$CAPTURE_SCAN"
if [ "$CAPTURE_EXAMINED" -lt "$CAPTURE_SITES_FLOOR" ]; then
    fail "the capture-status scan examined $CAPTURE_EXAMINED captures of the binary, below the floor of $CAPTURE_SITES_FLOOR — the scan lost its population (or sites were removed; lower CAPTURE_SITES_FLOOR in the same commit if deliberate)"
fi
if [ -n "$CAPTURE_REFUSED" ]; then
    fail "a capture runs the binary under test and drops its exit status (#2322): take it with '; rc=\$?' or '|| rc=\$?' on the same line or 'rc=\$?' as the next statement; capture first and filter the text afterwards:"
    printf '%s' "$CAPTURE_REFUSED" | sed 's/^/    /' >&2
fi
while IFS= read -r entry; do
    [ -n "$entry" ] || continue
    name=${entry%%|*}; why=${entry#*|}
    case "$name" in
        ''|[0-9]*|*[!A-Za-z0-9_]*) fail "CAPTURE_STATUS_ALLOW entry '$entry' does not start with a variable name" ;;
        *) if [ "$why" = "$entry" ] || [ -z "$(printf '%s' "$why" | tr -d '[:space:]')" ]; then
               fail "CAPTURE_STATUS_ALLOW entry '$name' has no reason — an exemption must say why"
           elif ! grep -qE "^(UNREAD|PIPED|MASKED) [^ ]+ $name " <<< "$CAPTURE_SCAN"; then
               fail "CAPTURE_STATUS_ALLOW exempts '$name', which names no refused capture — stale entry"
           fi ;;
    esac
done <<< "$CAPTURE_STATUS_ALLOW"
grep '^child-skip: ' <<< "$CAPTURE_SCAN" || fail "child skip audit produced no report"
echo "capture-status: examined=$CAPTURE_EXAMINED read=$CAPTURE_READ allowlisted=$CAPTURE_ALLOWED refused=$(printf '%s' "$CAPTURE_REFUSED" | grep -c .)"
if [ "$RC" -eq 0 ]; then
    echo "PASS: child-exit accounting present; $CHILD_SITES child-script sites (floor $CHILD_SITES_FLOOR), no bypass spellings; EIGS bound for $ENV_RUNTIME_CHILDREN environment-selectable child(ren)"
fi
exit "$RC"
