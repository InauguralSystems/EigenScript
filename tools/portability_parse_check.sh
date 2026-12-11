#!/bin/bash
# Parse every tracked *.sh under bash <= 3, and run the macOS shell gates
# under it. bash 3.2 scans <( ) without honouring comments, so -n is not
# enough. No old bash is an announced SKIP, not a pass. Callers read
# portability-parse: oracle-major=N from BASH_VERSINFO, not the banner.
set -u
cd "$(dirname "$0")/.." || { echo "portability-parse: ABORTED: cannot cd" >&2; exit 1; }
FILE_FLOOR="${PORTABILITY_FILE_FLOOR:-110}"
RUN_TARGETS="${PORTABILITY_RUN_TARGETS-tools/docs_claims_check.sh tools/child_exit_check.sh tools/suite_label_check.sh}"
RUN_N="${PORTABILITY_RUN_N:-3}"
MAX="${PORTABILITY_MAX_MAJOR:-3}"
OLD=""; MAJOR=""; TRIED=""; REJ=""
for cand in "${PORTABILITY_BASH:-}" "$HOME/.local/bin/bash32" /usr/local/bin/bash32 /bin/bash /usr/bin/bash; do
    [ -n "$cand" ] || continue
    TRIED="$TRIED $cand"
    [ -x "$cand" ] || continue
    m=$("$cand" -c 'echo ${BASH_VERSINFO[0]}' 2>/dev/null) || m=""
    case "$m" in
        ''|*[!0-9]*) REJ="$REJ $cand(no-BASH_VERSINFO)"; continue ;;
    esac
    if [ "$m" -gt "$MAX" ]; then REJ="$REJ $cand(major=$m)"; continue; fi
    OLD="$cand"; MAJOR="$m"; break
done
indexed="${PORTABILITY_FILES:-}"
if [ -z "$indexed" ]; then indexed=$(git -c safe.directory='*' ls-files '*.sh' 2>/dev/null) || indexed=""; fi
n=0; files=""
for f in $indexed; do
    if [ -f "$f" ]; then files="$files$f "; n=$((n + 1)); fi
done
if [ "${n:-0}" -lt "$FILE_FLOOR" ]; then
    echo "portability-parse: FAIL: git listed $n tracked *.sh (floor $FILE_FLOOR) — the audit is scanning almost nothing"
    exit 1
fi
# GNU userland accepts these convenient flags, but the macOS/BSD tools used by
# the merge queue do not.  This is a row in the portability gate rather than a
# new checker.  shell_token_lines() is the repository's shell tokenizer: it
# removes comments and skips heredoc bodies before command words are examined.
# Allowlist rows are exact path/kind pairs; every row must consume at least one
# live hit, so deleting the use without deleting its explanation is red.
GNU_FLAG_OUT=$(mktemp "${TMPDIR:-/tmp}/portability_gnu_flags.XXXXXX") || exit 2
trap 'rm -f "$GNU_FLAG_OUT"' EXIT
python3 - $files >"$GNU_FLAG_OUT" <<'PY'
import os
import sys
from pathlib import Path

sys.path.insert(0, str(Path.cwd() / "tools"))
from _derive_variants import SEPARATORS, shell_token_lines
from _shell_wrappers import WRAPPERS, WrapperArguments
from _shell_tokens import (TokenizerGap, assignment_split, emptied,
                           tokenize_prefix, unquote)

ALLOW = {
    ("tests/test_ci_portability.sh", "sed -i"): (
        "deliberate portability probe: failure is tested and the BSD-safe branch follows"),
    ("tools/consumer_acceptance.sh", "readlink -f"): (
        "consumer acceptance runs only in the pinned Linux container"),
    ("tests/run_all_tests.sh", "stat -c"): (
        "GNU probe is guarded; failure immediately selects BSD stat -f"),
    ("tools/strict_differential.sh", "stat -c"): (
        "GNU probe is guarded; failure immediately selects BSD stat -f"),
}
CONTROL = {"if", "then", "elif", "else", "do", "while", "until", "!", "time"}


def _argv(raw):
    """Read the command and any command it launches through a known wrapper."""
    raw = list(raw)
    # Quote removal is the shell's (the tokenizer's): `'sed' -i`, `s\ed -i`
    # and `$'sed' -i` all run sed.
    seg = [unquote(x) for x in raw]
    commands = []
    prefix = None
    while seg:
        # The word in front, with its expansions taken as empty when that
        # leaves a word: `${TMO:+$TMO }sed -i` and `$(Q)sed -i` run `sed`
        # when the expansion is empty.
        reading = emptied(raw[0])
        if reading:
            seg[0] = reading
        word = seg[0]
        # A leading assignment is what bash's own test says it is
        # (`m[${k[1]}]=v sed -i`), or -- as before -- any NAME=... once
        # quotes are stripped: over-broad keeps a flag in view, never hides
        # one.  A word that is nothing but expansions (`$TMO sed -i`,
        # `${WRAP:+nice} sed -i`, `"${run[@]}" sed -i`) holds a wrapper or
        # nothing, and the word after it is what runs.
        # A wrapper option's operand (or timeout's budget) may be held in
        # a variable. Elsewhere an expansion can vanish before the options:
        # env $(quiet) -i A=1 sed -i x f still runs sed.
        if (prefix and (prefix.needs_value or prefix.duration or reading != "")
                and prefix.consume(word, expansion=reading == "")):
            commands[-1].append(word)
            seg.pop(0)
            raw.pop(0)
            continue
        if word in CONTROL or reading == "" or assignment_split(raw[0]) is not None or (
                "=" in word and word.split("=", 1)[0].replace("_", "a").isalnum()):
            seg.pop(0)
            raw.pop(0)
            continue
        name = os.path.basename(word)
        if name in WRAPPERS:
            prefix = WrapperArguments(name)
            # Keep the wrapper's own options too (xargs -r), bounded at its
            # payload so `xargs echo -r` does not acquire an xargs option.
            commands.append([word])
            seg.pop(0)
            raw.pop(0)
            continue
        commands.append(seg)
        if name == "find":
            for action, begin, end in find_actions(seg):
                if action in FIND_EXEC:
                    commands.extend(_argv(raw[begin:end]))
        break
    return commands


def commands(toks):
    """Yield the argv readings of each command and its launched commands,
    including those in substitutions.

    TOKS are tokens the shell tokenizer read in context (shell_token_lines);
    a substitution's body is a command list of its own.  A redirection and
    its target are not words of the command (`env -i < f sed -i x`).  The
    additional reading starts at the word the tokenizer says the command
    RUNS (role 'command'): `time -p sed -i x` and
    `coproc sed -i x` run `sed`, and the first reading takes `-p` and
    `coproc` for it."""
    for tok in toks:
        for body in tok.subst:
            yield from commands(tokenize_prefix(body))
    texts = [";" if t.kind == "newline" else t.text for t in toks]
    start = 0
    for end in range(len(texts) + 1):
        if end != len(texts) and (toks[end].kind == "word" or texts[end] not in SEPARATORS):
            continue
        kept = [i for i in range(start, end)
                if toks[i].kind == "word" and toks[i].role not in ("target", "delimiter")]
        start = end + 1
        readings = _argv([texts[i] for i in kept])
        runs = next((n for n, i in enumerate(kept) if toks[i].role == "command"), 0)
        if runs:
            second = _argv([texts[i] for i in kept[runs:]])
            readings.extend(argv for argv in second if argv not in readings)
        if readings:
            yield readings


def option_words(args, operands=(), attached_operands=()):
    """Yield options, excluding `--` data and option operands.

    attached_operands names short options whose operand may occupy the rest of
    a bundle (for example grep's `-ePATTERN`).
    """
    i = 0
    while i < len(args):
        word = args[i]
        if word == "--":
            break
        if not word.startswith("-") or word == "-":
            i += 1
            continue
        yield word
        if word in operands:
            i += 2
            continue
        if word.startswith("--"):
            i += 1
            continue
        chars = word[1:]
        for pos, char in enumerate(chars):
            if char in attached_operands:
                if pos + 1 == len(chars):
                    i += 1
                break
        i += 1


def grep_has_perl(args):
    for word in option_words(args, ("-e", "-f"), ("e", "f")):
        if word.startswith("--"):
            if word == "--perl-regexp":
                return True
            continue
        for char in word[1:]:
            if char in ("e", "f"):
                break
            if char == "P":
                return True
    return False


FIND_EXEC = {"-exec", "-execdir", "-ok", "-okdir"}


def find_actions(argv):
    """Yield each action and its operand span. A pattern or format equal
    to '-exec' is data. A '+' ends a batch only following '{}'."""
    one_operand = {"-name", "-path", "-regex", "-iname", "-ipath", "-iregex",
                   "-type", "-xtype", "-user", "-group", "-perm", "-links",
                   "-inum", "-size", "-mtime", "-mmin", "-atime", "-amin",
                   "-ctime", "-cmin", "-newer", "-lname", "-ilname", "-printf",
                   "-fprint", "-fprint0", "-fls", "-maxdepth", "-mindepth",
                   "-uid", "-gid", "-samefile", "-regextype", "-files0-from",
                   "-fstype", "-used", "-wholename", "-iwholename", "-context"}
    i = 1
    while i < len(argv):
        action = argv[i]
        i += 1
        begin = i
        if action in FIND_EXEC:
            while i < len(argv) and argv[i] != ";":
                if argv[i] == "+" and i > begin and argv[i - 1] == "{}":
                    break
                i += 1
            yield action, begin, i
            i += 1
        elif action == "-fprintf":
            i += 2
        elif action in one_operand or action.startswith("-newer"):
            i += 1
            yield action, begin, i


def violation(argv):
    cmd = os.path.basename(argv[0])
    args = argv[1:]
    operand_options = {
        "date": ("-f", "--file", "-r", "--reference"),
        "realpath": ("--relative-to", "--relative-base"),
        "stat": ("--format", "--printf"),
    }.get(cmd, ())
    if cmd == "xargs":
        rule = WRAPPERS["xargs"]
        operand_options = {"-" + c for c in rule.short_values} | set(rule.long_values)
        options = list(option_words(args, operand_options, rule.short_values))
    else:
        options = list(option_words(args, operand_options))
    if cmd == "realpath" and any(x in ("-m", "-e") for x in options): return "realpath -m/-e"
    if cmd == "readlink" and "-f" in options: return "readlink -f"
    if cmd == "grep" and grep_has_perl(args): return "grep -P"
    if cmd == "date" and "-d" in options: return "date -d"
    if cmd == "stat" and "-c" in options: return "stat -c"
    if cmd == "find" and any(a == "-printf" for a, _, _ in find_actions(argv)): return "find -printf"
    if cmd == "xargs" and "-r" in options: return "xargs -r"
    sed_options = list(option_words(args, ("-e", "-f"), ("e", "f"))) if cmd == "sed" else []
    if cmd == "sed" and "-i" in sed_options:
        i = args.index("-i")
        # BSD-safe sed supplies the backup suffix as the next argument.  An
        # empty quoted token arrives here as ""; an option or sed program does not.
        if i + 1 == len(args) or args[i + 1] != "": return "sed -i"
    return None


# ---- driver: everything above is also loaded by tools/_shell_exec.py, which
# checks commands() against the commands bash runs (oracle O7)
hits = []
gaps = 0
for name in sys.argv[1:]:
    text = Path(name).read_text(encoding="utf-8", errors="replace")
    try:
        # A file bash accepts but the tokenizer stops on would be checked
        # only up to that line: refuse instead of passing on less.
        lines = shell_token_lines(text, name)
    except TokenizerGap as gap:
        gaps += 1
        print(f"gnu-flags: FAIL: INSTRUMENT ERROR: {gap}")
        continue
    for lineno, toks in lines:
        for readings in commands(toks):
            # A wrapper and its payload can each carry a different violation.
            for kind in dict.fromkeys(filter(None, map(violation, readings))):
                hits.append((name, lineno, kind))

used = set()
bad = gaps
allowed = 0
for name, lineno, kind in hits:
    key = (name, kind)
    if key in ALLOW:
        used.add(key); allowed += 1
    else:
        bad += 1
        print(f"gnu-flags: FAIL: {name}:{lineno}: GNU-only {kind}")
population = set(sys.argv[1:])
for key, reason in ALLOW.items():
    # PORTABILITY_FILES deliberately narrows self-test populations.  A waiver
    # is stale only when its owning file was part of this run.
    if key[0] in population and key not in used:
        bad += 1
        print(f"gnu-flags: FAIL: stale allowlist {key[0]} | {key[1]} | {reason}")
print(f"gnu-flags: {'OK' if not bad else 'FAIL'}: files={len(sys.argv)-1} "
      f"allowlisted-hits={allowed} failures={bad}")
raise SystemExit(bool(bad))
PY
GNU_FLAG_RC=$?
cat "$GNU_FLAG_OUT"
rm -f "$GNU_FLAG_OUT"
GNU_FLAG_OUT=""
if [ "${1:-}" = "--selftest" ]; then
    work=$(mktemp -d "${TMPDIR:-/tmp}/portability_parse_selftest.XXXXXX") || exit 2
    trap 'rm -rf "$work"' EXIT
    # Exercise a COPY of a real tools/ script, not a synthetic grammar that
    # might accidentally avoid constructs used by the checked population.
    cp "$0" "$work/plant.sh" || exit 2
    printf '%s\n' '# realpath -m is prose' "sed -i '' 's/x/y/' file" \
        "cat <<'DATA'" 'readlink -f /heredoc/data' 'DATA' 'echo clean' \
        "grep -F -e '-P' f" 'grep -- -P f' "sed -e '-i' f" >> "$work/plant.sh"
    if ! out=$(PORTABILITY_BASH=/bin/bash PORTABILITY_MAX_MAJOR=99 PORTABILITY_FILES="$work/plant.sh" PORTABILITY_FILE_FLOOR=1 PORTABILITY_RUN_TARGETS= PORTABILITY_RUN_N=0 bash "$0" 2>&1); then
        echo "SELFTEST FAILED: clean portability control was rejected"; printf '%s\n' "$out"; exit 1
    elif ! printf '%s\n' "$out" | grep -qF 'portability-parse: OK: files=1 checked=1 failures=0'; then
        echo "SELFTEST FAILED: clean portability control did not parse exactly one file"; printf '%s\n' "$out"; exit 1
    fi
    continued_line=$(($(wc -l < "$work/plant.sh") + 1))
    printf '%s\n' 'find tools \' "-name '*.sh' -printf '%h\\n'" \
        'grep -P x f' 'grep -FP x f' 'realpath -m /planted/path' >> "$work/plant.sh"
    if out=$(PORTABILITY_BASH=/bin/bash PORTABILITY_MAX_MAJOR=99 PORTABILITY_FILES="$work/plant.sh" PORTABILITY_FILE_FLOOR=1 PORTABILITY_RUN_TARGETS= PORTABILITY_RUN_N=0 bash "$0" 2>&1); then
        echo "SELFTEST FAILED: planted GNU-only flag was accepted"; exit 1
    elif ! printf '%s\n' "$out" | grep -F "gnu-flags: FAIL: $work/plant.sh:" | grep -qF 'GNU-only realpath -m/-e'; then
        echo "SELFTEST FAILED: GNU-only plant did not name file:line"; printf '%s\n' "$out"; exit 1
    elif ! printf '%s\n' "$out" | grep -qF "gnu-flags: FAIL: $work/plant.sh:$continued_line: GNU-only find -printf"; then
        echo "SELFTEST FAILED: continued find plant was not reported at its first line"; printf '%s\n' "$out"; exit 1
    elif [ "$(printf '%s\n' "$out" | grep -cF 'GNU-only grep -P')" -ne 2 ]; then
        echo "SELFTEST FAILED: separate and bundled grep -P plants were not both caught"; printf '%s\n' "$out"; exit 1
    fi
    cat > "$work/plant.sh" <<'WRAPPER_PLANTS'
env $(quiet) -i A=1 sed -i x f
timeout ${EXTRA:-} 3 sed -i x f
timeout "$BUDGET" sed -i x f
timeout -s KILL 30 sed -i x f
xargs -I{} sed -i x {}
setsid sed -i x f
nice -n 5 sed -i x f
stdbuf -o L sed -i x f
sudo -u nobody sed -i x f
find . -name '*.c' -exec sed -i x {} +
ionice -c 3 sed -i x f
xvfb-run -a sed -i x f
exec -a name sed -i x f
xargs -r timeout 5 sed -i x f
WRAPPER_PLANTS
    lines=$(wc -l < "$work/plant.sh")
    # These spellings are data for a command or an option, never GNU flags.
    cat >> "$work/plant.sh" <<'WRAPPER_CONTROLS'
xargs echo -r
xargs -I '-r' echo hello
find . -name '-exec' -o -name '-printf'
find . -exec printf '%s' '-printf' \;
WRAPPER_CONTROLS
    if out=$(PORTABILITY_BASH=/bin/bash PORTABILITY_MAX_MAJOR=99 PORTABILITY_FILES="$work/plant.sh" PORTABILITY_FILE_FLOOR=1 PORTABILITY_RUN_TARGETS= PORTABILITY_RUN_N=0 bash "$0" 2>&1); then
        echo "SELFTEST FAILED: wrapped GNU-only flags were accepted"; exit 1
    fi
    for ((line=1; line<=lines; line++)); do
        if ! printf '%s\n' "$out" | grep -Fxq "gnu-flags: FAIL: $work/plant.sh:$line: GNU-only sed -i"; then
            echo "SELFTEST FAILED: wrapper plant on line $line was missed"; printf '%s\n' "$out"; exit 1
        fi
    done
    if ! printf '%s\n' "$out" | grep -Fxq "gnu-flags: FAIL: $work/plant.sh:$lines: GNU-only xargs -r" ||
       ! printf '%s\n' "$out" | grep -Fxq "gnu-flags: FAIL: files=1 allowlisted-hits=0 failures=$((lines + 1))"; then
        echo "SELFTEST FAILED: xargs flag missed or wrapper data reported"; printf '%s\n' "$out"; exit 1
    fi
    printf '%s\n' '#!/bin/bash' 'if then' > "$work/plant.sh"
    if out=$(PORTABILITY_BASH=/bin/bash PORTABILITY_MAX_MAJOR=99 PORTABILITY_FILES="$work/plant.sh" PORTABILITY_FILE_FLOOR=1 PORTABILITY_RUN_TARGETS= PORTABILITY_RUN_N=0 bash "$0" 2>&1); then
        echo "SELFTEST FAILED: planted shell parse error was accepted"; exit 1
    elif [ "$(printf '%s\n' "$out" | grep -cF "$work/plant.sh does not parse under")" -eq 1 ] &&
         printf '%s\n' "$out" | grep -qF 'portability-parse: FAIL: files=1 checked=1 failures=1'; then
        echo "SELFTEST OK: clean BSD sed/comment/heredoc control passed; GNU flag and shell syntax plants caught"; exit 0
    fi
    echo "SELFTEST FAILED: plant did not produce exactly one parse failure"; printf '%s\n' "$out"; exit 1
fi
if [ "$GNU_FLAG_RC" -ne 0 ]; then exit 1; fi
if [ -z "$OLD" ]; then
    echo "portability-parse: NO OLD BASH ON THIS MACHINE — $n tracked *.sh were NOT parsed by an old shell,"
    echo "portability-parse: and $RUN_N gate(s) were NOT executed under one either."
    echo "portability-parse: looked for, in order:$TRIED"
    echo "portability-parse: rejected by their own version:${REJ:- (none)}"
    echo "portability-parse: every candidate qualifies only when its own BASH_VERSINFO[0] is <= $MAX."
    echo "portability-parse: this machine's /bin/bash reports major version $(/bin/bash -c 'echo ${BASH_VERSINFO[0]}' 2>/dev/null || echo '?')."
    echo "portability-parse: this run proves nothing about bash 3.2. Install one at ~/.local/bin/bash32."
    echo "portability-parse: SKIPPED (announced, not silent): files=$n checked=0 gates-run=0"
    exit 0
fi
ver=$("$OLD" --version 2>/dev/null | head -1)
bad=0; checked=0
err=""; log=""
cleanup() { [ -z "$err" ] || rm -f "$err"; [ -z "$log" ] || rm -f "$log"; }
trap cleanup EXIT
trap 'exit 2' HUP INT TERM
umask 077
err=$(mktemp "${TMPDIR:-/tmp}/portability_parse_err.XXXXXX") || {
    echo "portability-parse: ABORTED: cannot create diagnostic file" >&2; exit 1; }
log=$(mktemp "${TMPDIR:-/tmp}/portability_run.XXXXXX") || {
    echo "portability-parse: ABORTED: cannot create run log" >&2; exit 1; }
for f in $files; do
    checked=$((checked + 1))
    if ! "$OLD" -n "$f" 2>"$err"; then
        bad=$((bad + 1))
        echo "portability-parse: FAIL: $f does not parse under $ver"
        sed 's/^/    | /' "$err" | head -4
    fi
done
if [ "$checked" -ne "$n" ]; then
    echo "portability-parse: FAIL: examined $checked of $n files — the walk dropped some"
    exit 1
fi
echo "portability-parse: oracle=$OLD ($ver)"
echo "portability-parse: oracle-major=$MAJOR"
if [ "$bad" -eq 0 ]; then echo "portability-parse: OK: files=$n checked=$checked failures=0"
else echo "portability-parse: FAIL: files=$n checked=$checked failures=$bad"; fi
run_done=0; run_bad=0
for tgt in $RUN_TARGETS; do
    if [ ! -f "$tgt" ]; then
        echo "portability-run: FAIL: $tgt is in the run list and is not a file — the list names a gate this tree does not have"
        run_bad=$((run_bad + 1)); continue
    fi
    run_done=$((run_done + 1))
    t0=$(date +%s)
    "$OLD" "$tgt" >"$log" 2>&1
    rc=$?; t1=$(date +%s)
    if [ "$rc" -eq 0 ]; then
        echo "portability-run: ok: $tgt  exited 0 under $ver ($((t1 - t0))s)"
    else
        run_bad=$((run_bad + 1))
        echo "portability-run: FAIL: $tgt  exited $rc under $ver — this is what the macOS lane will do"
        sed 's/^/    | /' "$log"
    fi
done
if [ "$run_done" -ne "$RUN_N" ]; then
    echo "portability-run: FAIL: executed $run_done gate(s), $RUN_N declared — the run list shrank"
    exit 1
fi
if [ "$run_bad" -ne 0 ] || [ "$bad" -ne 0 ]; then
    echo "portability: FAIL: files=$n checked=$checked parse-failures=$bad; gates-run=$run_done run-failures=$run_bad"
    exit 1
fi
echo "portability: OK: files=$n checked=$checked parse-failures=0; gates-run=$run_done/$RUN_N run-failures=0 (oracle $ver)"
exit 0
