#!/bin/bash
# #2303/#2304: an unchecked exit status of 126 or 127 from a statement of a
# suite fragment fails the section that is running, on every bash the suite
# runs under (the macOS lane's bash 3.2 included).
#
# Before: a path that does not exist ("$TESTS_DIR/x.sh"), a launcher whose
# target does not exist (`timeout 30 x`) and a file that is not executable all
# leave $? = 126/127 and let the next line run; command_not_found_handle never
# sees them, and on bash 3.2 it does not run at all, so a bare undefined name
# failed open there too. The runner now carries an ERR trap
# (__eigs_unchecked_status in tests/run_all_tests.sh). This file plants each
# shape in a scratch fragment and runs the REAL runner over it on both of its
# paths:
#   sourced  the real preamble and everything from the fragment loop on (the
#            `. fragment` loop, [99p], the epilogue), verbatim: the path
#            `bash run_all_tests.sh` takes, with the inline sections elided.
#   plan     the real runner untouched, in section-plan mode
#            (EIGS_SUITE_SECTIONS), which inlines the fragment.
# Checked statements and a plain nonzero status stay green. A capture whose
# status ends 126/127 is judged at the next command: read there (`; rc=$?` or
# `rc=$?` as the next statement) it is green; followed by anything else, or
# ending the fragment, it fails once. A hook row left by a checked bare name
# does not hide a later path's 127. Then three mutations of a scratch runner,
# each of which must flip its cases: the trap line deleted (the 126/127
# plants come back green; a bare undefined name is still caught by the hook
# on bash >= 4, so that one case expects red there and green on bash 3.2),
# the deferral deleted (the read captures go red: the deferral is what makes
# them green, and they really end 126/127), and the deferred judgement deleted
# (the unread captures are named by nobody: the judgement is the witness).
# Usage: bash tests/test_unchecked_status_2303.sh --selftest [--sourced-only].
# Every runner is started with this file's own bash ($BASH), so
# `bash32 this --selftest` measures bash 3.2 (the plan path runs its runner
# with `bash` from PATH: put a bash 3.2 first on PATH to measure it there too).
# --sourced-only drops the section-plan cases: suite section [99o2] runs that
# on the macOS lane, whose suite takes the sourced path, so the macOS verdict
# does not depend on the planner's BSD-userland behaviour.
# Exit 0 all cases passed, 1 a case failed, 2 the harness could not run.
set -u
[ "${1:-}" = "--selftest" ] || { echo "usage: $0 --selftest [--sourced-only]"; exit 2; }
case "${2:-}" in
    '') PLAN_PATHS=plan ;;
    --sourced-only) PLAN_PATHS='' ;;
    *) echo "usage: $0 --selftest [--sourced-only]"; exit 2 ;;
esac
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ -x "$ROOT/src/eigenscript" ] || { echo "INSTRUMENT ERROR: build src/eigenscript first"; exit 2; }
SH="${BASH:-bash}"
MAJOR=$("$SH" -c 'echo ${BASH_VERSINFO[0]}')
PLAN_MAJOR=$(bash -c 'echo ${BASH_VERSINFO[0]}')
echo "unchecked-status selftest: runner bash major $MAJOR, plan runner $PLAN_MAJOR"
WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs_2303.XXXXXX") || exit 2
trap 'rm -rf "$WORK"' EXIT
PASS=0; FAIL=0
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); printf '%s\n' "${2:-}" | tail -15 | sed 's/^/      /'; }

T="$WORK/tree"
mkdir -p "$T" && cp -R "$ROOT/tests" "$ROOT/tools" "$T/" && cp -R "$ROOT/.github" "$T/.github" \
    && ln -s "$ROOT/src" "$T/src" && ln -s "$ROOT/lib" "$T/lib" || { echo "INSTRUMENT ERROR: cannot build scratch tree"; exit 2; }
# The real tree's lock is not ours to take; the scratch tree has its own. Run
# from inside the suite ([99o2]), the outer runner's exports must not be
# inherited either: a nested runner truncates the CHILD_LEDGER it is given,
# and under a section plan EIGS_PLAN_TESTS_DIR points it back at the REAL
# tree, whose lock the outer run holds (a deadlock, measured).
unset EIGS_TREE_LOCK_HELD EIGS_SUITE_SECTIONS EIGS_SUITE_CHANGED EIGS_SUITE_SHARD CHILD_LEDGER \
      TOLERATED_LSAN_REPORTS EIGS_PLAN_TESTS_DIR EIGS_PLAN_ACTIVE EIGS_SUITE_SECTION
rm -f "$T/tests/sections/"*.sh
RUNNER="$ROOT/tests/run_all_tests.sh"
first=$(grep -n '^echo "\[' "$RUNNER" | head -1 | cut -d: -f1)
seam=$(grep -n '^# EIGS_SECTION_FRAGMENTS$' "$RUNNER" | cut -d: -f1)
if [ -z "$first" ] || [ -z "$seam" ] || [ "$first" -ge "$seam" ]; then
    echo "INSTRUMENT ERROR: cannot find the first section ($first) or the fragment seam ($seam) in $RUNNER"; exit 2
fi
{ head -n $((first - 1)) "$RUNNER"; tail -n +"$seam" "$RUNNER"; } > "$T/tests/run_full.sh"
TRAP_LINE="trap '__eigs_unchecked_status \"\$?\" \"\$BASH_COMMAND\" \"\${#BASH_SOURCE[@]}\"' ERR"
[ "$(grep -cxF "$TRAP_LINE" "$T/tests/run_full.sh")" -eq 1 ] \
    || { echo "INSTRUMENT ERROR: the runner preamble does not install the ERR trap exactly once"; exit 2; }
FRAG="$T/tests/sections/zz-2303-plant.sh"
plant_section() {   # <label> <statement>... (a PASS row and a blank line follow them)
    local s
    printf 'echo "[%s] unchecked 126/127 plant (#2303)"\n' "$1"; shift
    for s in "$@"; do printf '%s\n' "$s"; done
    echo 'TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1)); echo "  PASS: the check after the plant"'
    echo 'echo ""'
}
plant() { plant_section zz2303 "$@" > "$FRAG"; }
plant_tail() {   # plant_tail <last statement> <statement>...: the fragment ends on <last statement>
    local last="$1"; shift
    plant "$@" && printf '%s\n' "$last" >> "$FRAG"
}
# RUN_MAJOR: the bash that ran the fragment. A plan runs as `bash PLAN`
# (tests/suite_plan.sh), so its bash is the one on PATH, not "$SH".
run_full() { OUT=$(cd "$T/tests" && "$SH" run_full.sh 2>&1); RC=$?; RUN_MAJOR=$MAJOR; }
run_plan() { OUT=$(cd "$T/tests" && EIGS_SUITE_SECTIONS='zz2303' "$SH" run_all_tests.sh 2>&1); RC=$?; RUN_MAJOR=$PLAN_MAJOR; }
plan_cases() { [ -n "$PLAN_PATHS" ]; }
FAIL_RE='^  FAIL: \[zz2303\] ran a command that could not run: '
named() {   # named <command text> <exit>: how many FAIL lines name it
    grep -E "$FAIL_RE" <<< "$OUT" | grep -cF ": $1 (exit $2, status unchecked"
}
expect_red() {   # expect_red <label> <command text, fixed string> <exit>: named exactly once
    local n; n=$(named "$2" "$3")
    if [ "$RC" -eq 1 ] && [ "$n" -eq 1 ]; then
        ok "$1"
    else
        bad "$1 (rc=$RC, $n FAIL line(s) naming [zz2303] and $2 with exit $3; want 1)" "$OUT"
    fi
}
expect_green() {   # expect_green <label>
    if [ "$RC" -eq 0 ] && grep -q 'RESULTS: [0-9]*/[0-9]* passed, 0 failed' <<< "$OUT" \
       && grep -q 'PASS: the check after the plant' <<< "$OUT"; then
        ok "$1"
    else
        bad "$1 (rc=$RC)" "$OUT"
    fi
}
P_PATH='"$TESTS_DIR/does_not_exist_plant.sh"'
P_LAUNCH='timeout 30 missing_cmd_plant'
P_NOEXEC='"$TESTS_DIR/../tools/selftests.d/README.md"'
P_BARE='undefined_cmd_plant_macos'
# Captures whose status is 126/127 (#2322's forms): read on the same line,
# read as the next statement, not read, and the fragment's last statement.
P_READ1='R1=$("$TESTS_DIR/read_plant.sh"); R1_RC=$?'
P_READ1_CMD='R1=$("$TESTS_DIR/read_plant.sh")'
P_READ2='R2=$("$TESTS_DIR/../tools/selftests.d/README.md")'
P_READ2_RC='R2_RC=$?'
P_UNREAD='U1=$("$TESTS_DIR/unread_plant.sh")'
P_END='E1=$("$TESTS_DIR/gone_at_end_plant.sh")'
READS=("$P_READ1" "$P_READ2" "$P_READ2_RC")

# A bare name: on bash >= 4 the hook records it first and the trap defers to
# it; on bash 3.2 there is no hook and the trap's FAIL is the report.
expect_bare_red() {   # expect_bare_red <label>
    local want="FAIL: [zz2303] ran a command that could not run: $P_BARE (exit 127, status unchecked"
    [ "$RUN_MAJOR" -ge 4 ] && want="FAIL: [zz2303] ran a command that does not exist: $P_BARE (exit 127"
    if [ "$RC" -eq 1 ] && grep -qF "$want" <<< "$OUT" \
       && [ "$(grep '^  FAIL:' <<< "$OUT" | grep -c "$P_BARE")" -eq 1 ]; then
        ok "$1"
    else
        bad "$1 (rc=$RC, want exactly one FAIL: $want)" "$OUT"
    fi
}
# The sourced path's fragment loop stops the suite on a fragment whose last
# status is nonzero, so a fragment that ends on a capture also prints that
# stop line; the capture itself must still be named exactly once.
STOP_LINE='  FAIL: zz-2303-plant.sh returned 127; the suite stops here'
# Checked statements are the row's own business, and a plain nonzero status
# (1) is not a command that could not run.
CHECKED=("$P_PATH 2>/dev/null || true" "if $P_LAUNCH 2>/dev/null; then :; fi" "! $P_NOEXEC 2>/dev/null" 'false')
CHECKED+=('false | cat' "( $P_PATH ) || :" "$P_PATH | cat || :")
# The condition can start on a different line from the "if".
CHECKED+=('if' "    $P_PATH | cat" 'then :; fi' 'if' "    ( $P_PATH )" 'then :; fi')

# A skipped pipeline earlier on the same line has no stage statuses.
CHECKED+=("false && : | cat; $P_PATH | cat || :" "true || : | cat; $P_PATH | cat || :")

# #2788: one statement per section. The hook can see a bare name on bash 5
# even when the ERR trap misses it, so also exercise a path in each position.
# Count ALL failure lines: eval and variable expansion can report the same
# missing command twice under different names.
COMPOUNDS=('missing_pipe_plant | cat' "$P_PATH | cat" '( missing_subshell_plant )' "( $P_PATH )"
           "eval '$P_PATH'" 'NOPE_CMD=undefined_variable_plant; $NOPE_CMD'
           "$P_PATH | missing_final_plant" "false && : | cat || :; $P_PATH | cat")
plant_compounds() {
    local i
    # All labels start with zz2303/, so one section plan runs them all.
    for i in "${!COMPOUNDS[@]}"; do
        # A longer, successful pipeline must not replay the preceding
        # failure while bash is still setting up the new stages.
        case "${COMPOUNDS[i]}" in
            *'| cat') plant_section "zz2303/$i" "${COMPOUNDS[i]}" ': | cat | cat | cat' ;;
            *)        plant_section "zz2303/$i" "${COMPOUNDS[i]}" ;;
        esac
    done
}
expect_compounds() {  # <path> [additional failures] [additional following checks]
    local runner=$1 i n checks section
    for i in "${!COMPOUNDS[@]}"; do
        if [ "$(grep -cF "  FAIL: [zz2303/$i] " <<< "$OUT")" -eq 1 ] \
           && grep -q "^  FAIL: \[zz2303/$i\] .*exit 127" <<< "$OUT"; then
            ok "$runner: ${COMPOUNDS[i]} fails its section exactly once"
        else
            section=$(sed -n "/^\[zz2303\/$i\] /,/^  PASS: the check after the plant/p" <<< "$OUT")
            bad "$runner: ${COMPOUNDS[i]} (expected exactly one failure in [zz2303/$i])" "${section:-$OUT}"
        fi
    done
    n=$((${#COMPOUNDS[@]} + ${2:-0}))
    checks=$((${#COMPOUNDS[@]} + ${3:-0}))
    if [ "$RC" -eq 1 ] && [ "$(grep -c '^  FAIL:' <<< "$OUT")" -eq "$n" ] \
       && grep -q "RESULTS: [0-9]*/[0-9]* passed, $n failed," <<< "$OUT" \
       && [ "$(grep -cxF '  PASS: the check after the plant' <<< "$OUT")" -eq "$checks" ]; then
        ok "$runner: the summary counts all $n failures, and every following check ran"
    else
        bad "$runner: wrong failure tally or early exit (rc=$RC)" "$OUT"
    fi
}

# ---- sourced path: one plant per run --------------------------------------
plant ':'
run_full; expect_green "control (sourced): an unplanted fragment is green"
plant "$P_PATH"
run_full; expect_red "path plant (sourced): a missing path-named command fails its section" "$P_PATH" 127
plant "$P_LAUNCH"
run_full; expect_red "launcher plant (sourced): timeout exec'ing a missing command fails its section" "$P_LAUNCH" 127
plant "$P_NOEXEC"
run_full; expect_red "not-executable plant (sourced): exit 126 fails its section" "$P_NOEXEC" 126
plant "$P_BARE"
run_full; expect_bare_red "bare-name plant (sourced): an undefined command fails its section once on bash $RUN_MAJOR"
plant "${CHECKED[@]}"
run_full; expect_green "checked controls (sourced): || true, an if condition, ! and a plain exit 1 stay green"
plant_compounds > "$FRAG"
run_full; expect_compounds sourced
plant "${READS[@]}"
run_full; expect_green "read captures (sourced): a 127 and a 126 capture whose status is read (same line, next statement) are green"
plant "$P_UNREAD"
run_full; expect_red "unread capture (sourced): a 127 capture followed by a statement that does not read \$? fails once" "$P_UNREAD" 127
plant_tail "$P_END" ':'
run_full
if grep -qxF "$STOP_LINE" <<< "$OUT"; then
    expect_red "capture ending the fragment (sourced): fails once, beside the loop's own stop" "$P_END" 127
else
    bad "capture ending the fragment (sourced): the fragment loop did not stop on the fragment's 127" "$OUT"
fi
# A hook row left by a CHECKED bare name (no ERR: it is an if condition) must
# not hide a later path's own 127: the trap skips only for THIS command's row.
plant 'if undefined_name_fp 2>/dev/null; then :; fi' '"$TESTS_DIR/nope_fp.sh"'
run_full
hook_n=$(grep -cF 'FAIL: [zz2303] ran a command that does not exist: undefined_name_fp (exit 127' <<< "$OUT")
want_hook=0; [ "$RUN_MAJOR" -ge 4 ] && want_hook=1
if [ "$hook_n" -eq "$want_hook" ]; then
    expect_red "an earlier hook row does not hide a later path 127 (sourced; hook rows on bash $RUN_MAJOR: $want_hook)" '"$TESTS_DIR/nope_fp.sh"' 127
else
    bad "an earlier hook row (sourced): $hook_n hook FAIL(s) for undefined_name_fp, want $want_hook on bash $RUN_MAJOR" "$OUT"
fi

# ---- section-plan path: each run plans the runner (seconds), so the plants
# share one fragment, and every plant must still be named by its own FAIL.
if plan_cases; then
    plant ':' "${CHECKED[@]}" "${READS[@]}"
    run_plan; expect_green "control (section plan): an unplanted fragment, the checked statements and the read captures are green"
    # Share the existing plan. Its last section has the five failures
    # checked below, one PASS, and must still end with the unread capture.
    {
        plant_compounds
        plant_section zz2303 "$P_PATH" "$P_LAUNCH" "$P_BARE" "$P_UNREAD"
        printf '%s\n' "$P_END"
    } > "$FRAG"
    run_plan
    expect_compounds "section plan" 5 1
    expect_red "path plant (section plan): a missing path-named command fails its section" "$P_PATH" 127
    expect_red "launcher plant (section plan): timeout exec'ing a missing command fails its section" "$P_LAUNCH" 127
    expect_bare_red "bare-name plant (section plan): an undefined command fails its section once on bash $RUN_MAJOR"
    expect_red "unread capture (section plan): a 127 capture followed by a statement that does not read \$? fails once" "$P_UNREAD" 127
    expect_red "capture ending the fragment (section plan): judged at the epilogue, fails once" "$P_END" 127
fi

# ---- mutations of the scratch runners, on both paths (the reduced sourced
# runner and the scratch tree's real runner, which the section plan is built
# from). mutate <old line> [<new line>]: the line must occur exactly once in
# each pristine runner; it is replaced, or deleted when no new line is given.
for g in run_full.sh run_all_tests.sh; do cp "$T/tests/$g" "$T/tests/$g.orig"; done
mutate() {
    local g
    for g in run_full.sh run_all_tests.sh; do
        [ "$(grep -cxF -- "$1" "$T/tests/$g.orig")" -eq 1 ] || return 1
        MUT_OLD="$1" MUT_NEW="${2-}" MUT_DEL="${2+keep}" awk '
            $0 == ENVIRON["MUT_OLD"] { if (ENVIRON["MUT_DEL"] == "keep") print ENVIRON["MUT_NEW"]; next }
            { print }' "$T/tests/$g.orig" > "$T/tests/$g" || return 1
        [ "$(grep -cxF -- "$1" "$T/tests/$g")" -eq 0 ] || return 1
    done
}
names_none() {   # names_none <command text> <exit>...: no FAIL line names any of them
    local n=0
    while [ "$#" -ge 2 ]; do n=$((n + $(named "$1" "$2"))); shift 2; done
    [ "$n" -eq 0 ]
}

# Deferral deleted: every assignment is judged at once, so the read captures
# go red. This is what shows they end 126/127 at all, and that the deferral
# alone is what keeps them green.
if ! mutate '    case "$2" in *=*) ;; *) lhs=- ;; esac' '    lhs=-'; then
    bad "no deferral: could not delete the deferral from the scratch runners -- harness bug" ""
else
    plant "${READS[@]}"
    run_full
    if [ "$(named "$P_READ2" 126)" -eq 1 ]; then
        expect_red "no deferral (sourced): the read captures are red again (the deferral is the witness)" "$P_READ1_CMD" 127
    else
        bad "no deferral (sourced): the 126 read capture was not named" "$OUT"
    fi
    if plan_cases; then
        run_plan
        if [ "$(named "$P_READ2" 126)" -eq 1 ]; then
            expect_red "no deferral (section plan): the read captures are red again" "$P_READ1_CMD" 127
        else
            bad "no deferral (section plan): the 126 read capture was not named" "$OUT"
        fi
    fi
fi
# Judgement deleted: the deferral still runs, but never reports, so nothing
# names the unread captures. On the sourced path the loop's own stop is left.
if ! mutate '    __eigs_status_fail "$__EIGS_DEFER_LABEL" "$__EIGS_DEFER_CMD" "$__EIGS_DEFER_STATUS"'; then
    bad "no judgement: could not delete the deferred judgement from the scratch runners -- harness bug" ""
else
    plant_tail "$P_END" "$P_UNREAD"
    run_full
    if names_none "$P_UNREAD" 127 "$P_END" 127 && [ "$RC" -eq 1 ] \
       && [ "$(grep -c '^  FAIL:' <<< "$OUT")" -eq 1 ] && grep -qxF "$STOP_LINE" <<< "$OUT"; then
        ok "no judgement (sourced): the unread captures are named by nobody; only the loop's stop is left (the judgement is the witness)"
    else
        bad "no judgement (sourced, rc=$RC): want no FAIL naming the captures and only the loop's stop line" "$OUT"
    fi
    if plan_cases; then
        run_plan
        if names_none "$P_UNREAD" 127 "$P_END" 127; then
            expect_green "no judgement (section plan): the unread captures are green again"
        else
            bad "no judgement (section plan): a capture was still named" "$OUT"
        fi
    fi
fi

# Trap deleted: the 126/127 plants come back green.
# expect_gutted <label>: no trap FAIL at all. On bash >= 4 the hook still
# names the bare plant (its one FAIL); on bash 3.2 the run is green (#2304).
expect_gutted() {
    local fails
    fails=$(grep -c '^  FAIL:' <<< "$OUT")
    if [ "$RUN_MAJOR" -ge 4 ]; then
        if [ "$RC" -eq 1 ] && [ "$fails" -eq 1 ] \
           && grep -q "^  FAIL: \[zz2303\] ran a command that does not exist: $P_BARE" <<< "$OUT"; then
            ok "$1 (bash $RUN_MAJOR: only the hook's FAIL for the bare name is left)"
        else
            bad "$1 (bash $RUN_MAJOR, rc=$RC, $fails FAIL line(s); want only the hook's for $P_BARE)" "$OUT"
        fi
    else
        expect_green "$1 (bash $RUN_MAJOR: no hook, so the bare name is green too)"
    fi
}
if ! mutate "$TRAP_LINE"; then
    bad "gutted: could not remove the trap from the scratch runners -- harness bug" ""
else
    plant "$P_PATH" "$P_LAUNCH" "$P_NOEXEC" "$P_UNREAD"
    run_full; expect_green "gutted (sourced): without the trap the path, launcher, 126 and unread-capture plants are green again (the trap is the witness)"
    plant "$P_BARE"
    run_full; expect_gutted "gutted (sourced): the bare-name plant without the trap"
    if plan_cases; then
        plant "$P_PATH" "$P_LAUNCH" "$P_BARE" "$P_UNREAD"
        run_plan; expect_gutted "gutted (section plan): without the trap the path, launcher and unread-capture plants are green again"
    fi
fi

echo "unchecked-status selftest: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
