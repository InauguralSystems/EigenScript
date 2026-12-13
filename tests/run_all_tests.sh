#!/bin/bash
# Note: no `set -e`. This is a test runner — it must continue past a failing
# command and report its own PASS/FAIL tally. With `set -e`, any .eigs program
# that legitimately exits non-zero (an uncaught runtime error, or a probe that
# intentionally hits a missing builtin in the minimal build) would abort the
# whole suite.
# #1160: a generated section-plan runner lives outside tests/, so it has to be
# told where tests/ is. Unset — every ordinary invocation — this resolves from
# $0 exactly as before.
__EIGS_RUNNER=$0
case "$__EIGS_RUNNER" in /*) ;; *) __EIGS_RUNNER="$PWD/$0" ;; esac
TESTS_DIR="${EIGS_PLAN_TESTS_DIR:-$(cd "$(dirname "$0")" && pwd)}"
# The suite, not just the makes it happens to invoke, owns the tree while it
# runs (#1986).  Pass this shell's PID to the normal holder: its polling loop
# releases the lock on every exit path, including signals and early failures.
# `make test` exports the flag because its parse-time holder already owns the
# same lock; a direct suite takes it here.  In both cases inner makes inherit
# the flag and cannot wait on their own suite.
if [ -z "${EIGS_TREE_LOCK_HELD:-}" ]; then
    "$BASH" "$TESTS_DIR/../tools/tree_lock.sh" "$TESTS_DIR/.." $$ || exit 1
fi
export EIGS_TREE_LOCK_HELD=1
# Golden section transcripts (#1298). `--bless <label>` is the runner's one
# argument: it rewrites one section's tests/golden/ files and exits. Any other
# argument is refused; the runner used to ignore its arguments, so a typo ran
# the whole suite.
. "$TESTS_DIR/golden_lib.sh" || exit 1
# Candidate mode is an explicit private invocation, never inherited state.
# Its label's section writes candidates instead of comparing, so its run exits
# 0 whatever that output is: only the bless driver's work directory takes it.
unset EIGS_GOLDEN_BLESS_DIR EIGS_GOLDEN_BLESS_LABEL GOLDEN_VARIANT
if [ "${1:-}" = --golden-candidate ] && [ "$#" -eq 3 ] && golden_candidate_dir "$3"; then
    export EIGS_GOLDEN_BLESS_LABEL=$2 EIGS_GOLDEN_BLESS_DIR=$3
elif [ "$#" -gt 0 ]; then
    golden_cli "$@"; exit $?
fi
export WERROR_FLAGS_FILE="$TESTS_DIR/../tools/werror_flags.txt"
. "$TESTS_DIR/../tools/read_werror_flags.sh" || exit 1
export EIGS_TEST_DIR="$TESTS_DIR"
. "$TESTS_DIR/failure_output.sh" || exit 1
. "$TESTS_DIR/suite_program_env.sh" || exit 1
. "$TESTS_DIR/gfx_headless.sh" || exit 1
. "$TESTS_DIR/timeout_select.sh" || exit 1
. "$TESTS_DIR/diagnostic_capture.sh" || exit 1
. "$TESTS_DIR/jit_fixture.sh" || exit 1
cd "$TESTS_DIR/../src" || { echo "cannot cd to src"; exit 1; }

# Shard and changed-sections modes (EIGS_SUITE_SHARD / EIGS_SUITE_CHANGED).
. "$TESTS_DIR/suite_plan.sh" || exit 1

PASS=0
FAIL=0
TOTAL=0
LEAKED=0
# A section that SKIPPED measured nothing, and round 5's ILP32 gate (deleted, #1274) proved that
# "measured nothing" is invisible here: the section subtracted itself from
# TOTAL and the RESULTS line said nothing at all, so a lane that examined 23
# translation units last week and 0 this week read exactly like a clean run
# (measured by a blind critic, 2026-09-21). Every lane now prints `skipped=N`,
# `skipped=0` included — a zero that is printed is a claim; a number that is
# absent is not reviewable.
SKIPPED=0

# Use the planner's one section-header grammar at runtime too.  The planner
# validates that every selected header has this shape; asking it for the same
# predicate keeps execution accounting from growing a second, drifting
# matcher (#1354).
EIGS_SECTION_HEADER_RE=$(bash "$TESTS_DIR/../tools/section_plan.sh" --header-regex) || exit 1
SECTION_OUTCOME_VIOLATIONS=0

# Validate a TAP-style child ledger.  The child owns the plan; every parent uses
# this one predicate so missing, duplicate, malformed, short and failed plans
# have identical verdicts (#2051).
# Through TESTS_DIR like every helper above: the shard planner assembles this
# runner into /tmp and points EIGS_PLAN_TESTS_DIR at the tree, so a
# $(dirname "$0") path resolved to /tmp/../tools and every plan check failed
# with "child_plan_ok: command not found" (#2088 ASan shards, 2026-10-28).
. "$TESTS_DIR/../tools/child_plan.sh" || exit 1

# ONE helper prints a section-level skip and counts it. Round 6 incremented
# SKIPPED at exactly ONE site (the since-deleted ILP32 gate) while this file has ~40 lines
# that put a SKIP marker on a run's stdout — so the pushed head's own
# `linux / gcc` log printed `RESULTS: 5282/5282 passed, 0 failed, 0 skipped`
# beneath nine of them, including the former [99i] cache skip
# (measured by a blind critic, 2026-09-21).
# A printed zero is a claim, and that one was false on every lane.
#
# WHAT GOES THROUGH HERE: a SECTION-LEVEL skip — one where the section's
# verdict IS the skip, i.e. it contributed no PASS and no FAIL on this lane.
# Several of those used to add PASSes instead (the bench asset, the --pkg
# rows, [99c], [99d], [137]); a skip counted as a pass is the same disease one
# layer down, so they are counted here and NOT in PASS.
#
# WHAT DOES NOT: a SUB-CHECK skip, one line inside a section that still PASSes
# on its other checks. Ten of those remain, by design, and they are pinned by
# NAME in tools/section_plan.sh --skip-audit (suite section [99w]), which fails
# when a new bare `SKIP:` line appears in this file without a reviewed reason.
# Individually counted sub-checks also use this helper, including the [99u]
# fatal-OOM witness and [70d]'s peak-RSS half (skip reasons in
# tests/temporal_memory_skip_allowlist.txt).
# A relay hands this helper the child's own line; the prefix is normalised so
# exactly one `  SKIP: ` is printed however the child spelled it.
section_skip() {
    local __sk_reason="$1"
    __sk_reason=${__sk_reason#"${__sk_reason%%[! 	]*}"}
    __sk_reason=${__sk_reason#SKIP:}
    __sk_reason=${__sk_reason#"${__sk_reason%%[! 	]*}"}
    echo "  SKIP: $__sk_reason"
    SKIPPED=$((SKIPPED + 1))
}

# A child called inside $(...) cannot update SKIPPED in the parent shell.
# Require a new section_skip for each accepted skip-only child before this
# section closes, even when another assertion already gave it an outcome.
__eigs_child_skip_tally() {
    [ -s "$CHILD_LEDGER.skips" ] || return 0
    local before name needed=0
    while read -r before name; do
        if [ "$needed" -lt "$before" ]; then needed=$before; fi
        needed=$((needed + 1))
        if [ "$SKIPPED" -lt "$needed" ]; then
            echo "  FAIL: $name reported only skips without a counted section_skip (#2318)"
            FAIL=$((FAIL + 1)); TOTAL=$((TOTAL + 1))
        fi
    done < "$CHILD_LEDGER.skips"
    rm -f "$CHILD_LEDGER.skips"
}

# ---- per-section wall time (#1160 round 4) --------------------------------
# Sharding the ASan suite across parallel CI jobs needs per-section COST, not
# per-section count, and a cost nobody measures is a guess. `echo` is shadowed
# here for the same reason `bash` already is below: one seam beats 263 call
# sites. Every line that OPENS a section — the `[nn] Title` convention that
# tools/suite_label_check.sh already polices — closes the timer on the previous
# section and prints
#     SECTION_TIME: [nn] <seconds>
# tests/section_weights.txt is regenerated from those lines (see docs/CI.md).
#
# Cost: one bash function call per echo. Measured over a full run: under 0.2 s.
# `EPOCHREALTIME` is bash 5; macOS ships bash 3.2, so $SECONDS is the fallback
# and the timer degrades to whole seconds there rather than failing.
# Set EIGS_SECTION_TIME=0 to silence the lines (the timing still costs nothing).
: "${EIGS_SECTION_TIME:=1}"
__eigs_now_us() {
    local t
    if [ -n "${EPOCHREALTIME:-}" ]; then
        t=${EPOCHREALTIME/,/.}
        builtin echo "${t%.*}${t#*.}"
    else
        builtin echo "$(( SECONDS * 1000000 ))"
    fi
}
__EIGS_SEC_LABEL=""
__EIGS_SEC_T0=""
__EIGS_SEC_TOTAL0=0
__EIGS_SEC_SKIPPED0=0
__EIGS_LOCK_TEST_SEAM=0
__eigs_section_close() {
    [ -n "$__EIGS_SEC_LABEL" ] || return 0
    local now d section_total section_skipped
    # Before the outcome rule: a section whose only statement was an undefined
    # command has an outcome now, and it is FAIL (defined further down, hq#58).
    __eigs_undefined_commands_tally
    __eigs_child_skip_tally
    # Likewise a golden transcript the section opened and never closed: its
    # output was never compared, and that is a FAIL (tests/golden_lib.sh, #1298).
    golden_section_close
    now=$(__eigs_now_us)
    d=$(( now - __EIGS_SEC_T0 ))
    [ "$d" -ge 0 ] || d=0
    section_total=$((TOTAL - __EIGS_SEC_TOTAL0))
    section_skipped=$((SKIPPED - __EIGS_SEC_SKIPPED0))
    # At least one assertion or at least one skip: a section may skip several
    # sub-checks ([80b] skips two). Only "nothing at all" is the vanish class.
    if [ "$section_total" -le 0 ] && [ "$section_skipped" -le 0 ]; then
        builtin printf '  FAIL: section %s has no outcome (TOTAL delta=%d, SKIPPED delta=%d)\n' \
            "$__EIGS_SEC_LABEL" "$section_total" "$section_skipped"
        SECTION_OUTCOME_VIOLATIONS=$((SECTION_OUTCOME_VIOLATIONS + 1))
    fi
    [ "$EIGS_SECTION_TIME" = "1" ] &&         builtin printf 'SECTION_TIME: %s %d.%02d\n' "$__EIGS_SEC_LABEL" "$(( d / 1000000 ))" "$(( (d % 1000000) / 10000 ))"
    __EIGS_SEC_LABEL=""
    # Test-only seam rendezvous for the tree-lock lifetime selftest.  The
    # directory is private to that test; ordinary runs execute only this
    # empty-variable check.
    if [ -n "${EIGS_LOCK_TEST_SEAMS:-}" ]; then
        __EIGS_LOCK_TEST_SEAM=$((__EIGS_LOCK_TEST_SEAM + 1))
        : >"$EIGS_LOCK_TEST_SEAMS/seam-$__EIGS_LOCK_TEST_SEAM"
        while [ -e "$EIGS_LOCK_TEST_SEAMS/hold-$__EIGS_LOCK_TEST_SEAM" ]; do sleep 0.02; done
    fi
    return 0
}
echo() {
    if [[ "${1:-}" =~ $EIGS_SECTION_HEADER_RE ]]; then
        __eigs_section_close
        __EIGS_SEC_LABEL="${1%%]*}]"
        EIGS_SUITE_SECTION="$__EIGS_SEC_LABEL"
        export EIGS_SUITE_SECTION
        __EIGS_SEC_T0=$(__eigs_now_us)
        __EIGS_SEC_TOTAL0=$TOTAL
        __EIGS_SEC_SKIPPED0=$SKIPPED
        if [ "${EIGS_BINARY_TRACE:-0}" = 1 ]; then
            # Diagnostic only: retain alias identity at every section seam.
            # The #681 checksum guard below remains the verdict.
            local identity
            identity=$(stat -L -c '%d:%i size=%s mtime=%y' ./eigenscript 2>/dev/null) ||
                identity=$(stat -L -f '%d:%i size=%z mtime=%m' ./eigenscript 2>/dev/null) || identity=missing
            builtin printf 'BINARY_SEAM: time_us=%s section=%s %s\n' "$__EIGS_SEC_T0" "$__EIGS_SEC_LABEL" "$identity"
        fi
    fi
    builtin echo "$@"
}


# Runaway guard for every .eigs invocation (test blocks via check_eigs_suite,
# and the [97] example programs). GNU `timeout` is the backstop; on a stock
# macOS (BSD userland) it isn't present, so fall back to gtimeout, or to no
# wrapper (degrade rather than fail). This is a RUNAWAY backstop, not a latency
# assertion: the budget is deliberately generous so it never fires on a
# slow-but-working test on the slow dev box (N3350, examples take up to ~60s
# under ASan — see #616), only on a genuine hang (an infinite loop in a test
# file, #648). Override with EIGS_TEST_TIMEOUT (seconds) to demonstrate the
# guard fast without burning the full budget.
: "${EIGS_TEST_TIMEOUT:=180}"

# Bytecode-verifier self-check: hold the C compiler's OWN output to the verifier
# that gates untrusted chunks (chunk_verify, including the stack-height pass that
# closed the sandbox_run underflow). The pass models the stack effect of ~90
# opcodes, and a row that drifts out of lockstep with vm.c fails silently in both
# directions — too strict refuses legitimate bytecode from an external producer
# (ouroboros' self-hosted codegen), too lax reopens the hole. Every .eigs the
# suite already runs becomes a sample of that table for one O(code_len) walk per
# compile; a mismatch exits 70 naming the chunk and the offset, which rc_ok
# fails. Set EIGS_VERIFY_SELF=0 to opt a run out.
: "${EIGS_VERIFY_SELF:=1}"
export EIGS_VERIFY_SELF

eigs_timeout_select "$EIGS_TEST_TIMEOUT"

# Binary fingerprint guard (#681). src/eigenscript is a hard link to the
# last `make` variant target (#740); re-pointing it mid-suite — or relinking
# the same variant — swaps the binary under us and invalidates the tally.
# Record a fingerprint at suite start and re-check at section seams. (stat
# -L and the symlink-aware [99d] restore below cost nothing on a hard link
# and keep the guard correct if the alias is ever a symlink.)
EIGS_BIN="./eigenscript"
# RUNTIME IDENTITY FOR EVERY CHILD (#1188). Eight child tests resolve their
# runtime as `${EIGS:-<some default>}`, so an EIGS inherited from the
# environment chooses the binary they measure. A blind critic exported one at
# a healthy build, ran the suite's own string-scaling section against the
# PRE-FIX quadratic tree, and got a clean PASS. Binding it at each dispatch
# site would work exactly until the next site forgot, so it is bound ONCE
# here, centrally, the way #988's child accounting is central: the cwd is
# already this suite's src directory (the cd at the top of this file), so
# $EIGS_BIN resolves against it, and the absolute form survives the children
# that cd into fixture directories. Children that hard-set their own EIGS are
# unaffected; nothing in the runtime reads a bare `EIGS`.
EIGS="$PWD/${EIGS_BIN#./}"
export EIGS

eigs_binary_fingerprint() {
    # -L: dereference — cksum reads through a symlink, so the size/mtime
    # half must describe the same file the cksum half does (#740 made
    # src/eigenscript a symlink to build/<variant>/eigenscript).
    local cksum size mtime
    cksum=$(cksum "$EIGS_BIN")
    if stat -L -c '%s %Y' "$EIGS_BIN" >/dev/null 2>&1; then
        read -r size mtime <<<"$(stat -L -c '%s %Y' "$EIGS_BIN")"
    else
        read -r size mtime <<<"$(stat -L -f '%z %m' "$EIGS_BIN")"
    fi
    printf '%s %s %s\n' "$cksum" "$size" "$mtime"
}

# #1089: the alias must be CURRENT before the fingerprint is recorded. A
# `make` that fails partway leaves the previous binary linked, and a suite
# launched afterwards measures that binary against the current sources and
# tests (bought 2026-09-03: 25 failures from a debug print whose source had
# already been reverted; `grep` on the tree answered 0). The #681 guard
# cannot see it -- it detects a binary that CHANGES during the run, not one
# stale at the start. Same answer as tests/aux_binary.sh for eigenlsp/eigsdap:
# ask the build system (`make -q <target>`, the real post-expansion
# dependency graph), never an mtime glob. The variant is whichever
# build/<variant>/eigenscript the alias is hard-linked to, and that FILE is
# the make target queried (the phony goals always answer "remake"). No matching variant (a binary carried
# in from elsewhere) or a `make -q` error is reported and NOT gated on --
# the suite cannot decide, so it says so instead of pretending.
ensure_binary_current() {
    local variant target rc resolved_after
    EIGS_ACTIVE_VARIANT=""
    EIGS_ACTIVE_VARIANT_RC=0
    variant=$("$TESTS_DIR/../tools/active_variant.sh" "$TESTS_DIR/..")
    rc=$?
    # Preserve the resolver's classification for sections which depend on a
    # make-created alias.  In particular, 1 means a valid build.sh binary,
    # while 2 means an ambiguous alias and must not be mistaken for that case.
    EIGS_ACTIVE_VARIANT_RC=$rc
    if [ "$rc" -ne 0 ]; then
        echo "  NOTE: src/eigenscript is not hard-linked to any build/<variant>/eigenscript -- freshness not checked (#1089)"
        return 0
    fi
    # Keep the inode resolver's answer available to sections that must exercise
    # the build/<variant> path itself rather than the src/ alias (#1679).
    EIGS_ACTIVE_VARIANT=$variant
    # The FILE target, not the phony goal: `make -q build` is always
    # "needs remaking" because `build` is .PHONY.
    target="build/$variant/eigenscript"
    make -q --no-print-directory -C .. "$target" >/dev/null 2>&1; rc=$?
    if [ "$rc" -eq 0 ]; then return 0; fi
    if [ "$rc" -ne 1 ]; then
        echo "  NOTE: make -q $target answered rc=$rc -- freshness not checked (#1089)"
        return 0
    fi
    # Rebuild through the variant's GOAL, not the file: only the goal
    # re-points the src/eigenscript hard link (RELINK); rebuilding the file
    # alone left the alias on the old inode (found by the plant).
    local goal; goal=$("$TESTS_DIR/../tools/active_variant.sh" --goal "$TESTS_DIR/..") || goal="$variant"
    echo "  NOTE: src/eigenscript ($variant) is older than its sources -- rebuilding (make $goal) (#1089)"
    if ! make --no-print-directory -C .. "$goal" >/dev/null 2>&1; then
        echo "ERROR: rebuild of src/eigenscript ($goal) FAILED -- the linked binary is stale and the suite will not run it (#1089)"
        exit 1
    fi
    resolved_after=$("$TESTS_DIR/../tools/active_variant.sh" "$TESTS_DIR/.." 2>/dev/null)
    if [ "$resolved_after" = "$variant" ] && ! make -q --no-print-directory -C .. "$target" >/dev/null 2>&1; then
        echo "ERROR: src/eigenscript is still stale after the rebuild (#1089)"
        exit 1
    fi
}

record_binary_fingerprint() {
    if [ ! -f "$EIGS_BIN" ]; then
        echo "ERROR: $EIGS_BIN not found — cannot run suite"
        exit 1
    fi
    ensure_binary_current
    EIGS_BIN_FINGERPRINT=$(eigs_binary_fingerprint)
}

check_binary_fingerprint() {
    local current
    if [ ! -f "$EIGS_BIN" ]; then
        echo "ERROR: src/eigenscript changed during the run (rebuilt mid-suite) — results are invalid."
        exit 1
    fi
    current=$(eigs_binary_fingerprint)
    if [ "$current" != "$EIGS_BIN_FINGERPRINT" ]; then
        echo "ERROR: src/eigenscript changed during the run (rebuilt mid-suite) — results are invalid."
        exit 1
    fi
}

# A leak-only nonzero exit increments the warning tally (currently 0).
# The cycle collector reclaims closure cycles on worker threads as well.
# Sections [87] and [101] gate these cases strictly; docs/CLOSURE_CYCLE_GC.md
# describes the collector's threading behaviour.
#
# #969: this used to tolerate ANY output containing the LeakSanitizer marker,
# so a heap-use-after-free or a UBSan diagnostic riding along in the same
# capture was counted as a tolerated leak and the run went green. The
# classification now lives in tests/lsan_classify.sh, is shared with
# test_sigusr1_dump.sh, and is mutation-proven by tests/test_lsan_classify.sh.
# A HARD diagnostic fails at ANY exit code, including 0. The repo's ASAN_FLAGS
# (Makefile) do not pass -fno-sanitize-recover, so GCC's UBSan checks are
# recoverable: a program hits signed-integer-overflow, prints
#   file.c:3:36: runtime error: signed integer overflow: 2147483647 + 1 ...
# then CONTINUES and exits 0. ASan under halt_on_error=0 behaves the same way
# for a double-free. An `[ "$1" = "0" ] && return 0` fast path never looks at
# the output in either case, so the diagnostic is tolerated exactly the way
# #969 was — the fix for #969 does not cover it, because the masking happens
# before the classifier is consulted rather than inside it.
. "$TESTS_DIR/lsan_classify.sh"
TOLERATED_LSAN_REPORTS=$(mktemp "${TMPDIR:-/tmp}/eigs-lsan-observed.XXXXXX") || exit 1
: > "$TOLERATED_LSAN_REPORTS"
export TOLERATED_LSAN_REPORTS

rc_ok() {
    local _cls
    # rc_ok is export -f'd into child shells (sections [99c]/[99d]). `export -f`
    # carries only the functions it NAMES, so a child that got rc_ok without
    # lsan_classify would run `lsan_classify: command not found`, take $? = 127,
    # and invert BOTH bars at once: 127 is not 1 so a hard diagnostic at rc=0
    # would be tolerated, and 127 is not 0 so genuine leak-only output would be
    # failed. That is silent in a child shell. Refuse loudly instead — a missing
    # classifier is a broken harness, never a verdict.
    if ! declare -F lsan_classify >/dev/null 2>&1; then
        echo "  FAIL: rc_ok called without lsan_classify in scope — harness bug;" \
             "add it to the export -f list at this call site" >&2
        return 1
    fi
    lsan_classify "$2"
    _cls=$?
    # hard: never tolerated, whatever the exit code says.
    [ "$_cls" -eq 1 ] && return 1
    [ "$1" = "0" ] && return 0
    if [ "$_cls" -eq 0 ]; then
        LEAKED=$((LEAKED + 1))
        printf '%s — leak-only nonzero exit (full report in section log)\n' "${EIGS_SUITE_SECTION:-unlabelled}" >> "$TOLERATED_LSAN_REPORTS"
        return 0
    fi
    return 1
}

# rc_expect WANT RC OUTPUT — rc_ok for a row that expects a SPECIFIC exit code,
# usually the language's error exit, 1 (#2306). Those rows used to compare the
# code alone (`[ "$rc" -eq 1 ]`, `-ne 0`, or check_exit with the output sent to
# /dev/null), and 1 is also ASan's and UBSan's halt exit code: a
# heap-use-after-free on the error path, reported AFTER the expected
# diagnostic, gave rc=1 plus the marker, and the row passed. The classifier
# decides first, the exit code second:
#   hard  -> fail at ANY exit code (a recoverable UBSan report keeps rc 0/1)
#   leak  -> the sanitizer's exit code replaced the program's, so the code
#            proves nothing; tolerated exactly as rc_ok does, through the
#            ledger that the reviewed-baseline gate (lsan_baseline_check)
#            refuses to grow
#   none  -> the exit code must equal WANT exactly
rc_expect() {
    local _cls
    if ! declare -F lsan_classify >/dev/null 2>&1; then
        echo "  FAIL: rc_expect called without lsan_classify in scope — harness bug" >&2
        return 1
    fi
    lsan_classify "$3"
    _cls=$?
    [ "$_cls" -eq 1 ] && return 1
    if [ "$_cls" -eq 0 ]; then
        LEAKED=$((LEAKED + 1))
        printf '%s — leak-only nonzero exit (full report in section log)\n' "${EIGS_SUITE_SECTION:-unlabelled}" >> "$TOLERATED_LSAN_REPORTS"
        return 0
    fi
    [ "$2" = "$1" ]
}

# A check starts a line, flush left or after the standard two spaces.
# Do not count diagnostics quoting markers, or nested, indented output.
# The prefix is a literal supplied by the section, never child output.
child_counts() {  # prefix text
    local line p=0 f=0
    while IFS= read -r line; do
        case "$line" in
            'PASS:'*|'  PASS:'*) p=$((p + 1)) ;;
            'FAIL:'*|'  FAIL:'*) f=$((f + 1)) ;;
        esac
    done <<< "$2"
    printf -v "${1}_PASS" '%d' "$p"
    printf -v "${1}_FAIL" '%d' "$f"
}

child_failures() {
    grep -E '^(  )?FAIL:' <<< "$1"
}

CHILD_TALLY=
child_reported_failure() {  # text status script-name
    local seen_PASS seen_FAIL last summary
    child_counts seen "$1"
    [ "$seen_FAIL" -gt 0 ] || return 1
    last=${1##*$'\n'}
    # test_examples.sh frames its summary with a separator.
    if [ "$3" = test_examples.sh ] && [[ $last == ===* ]]; then
        last=${1%$'\n'*}
        last=${last##*$'\n'}
    fi
    summary="$CHILD_TALLY: $seen_PASS passed, $seen_FAIL failed"
    if [ "$3" = test_lsan_classify.sh ]; then
        summary="[lsan-classify] $seen_PASS passed, $seen_FAIL failed"
    fi
    case "$3" in
        test_examples.sh)
            [[ $last =~ ^"  $summary",\ [0-9]+\ skipped\ \([0-9]+\ total\)$ ]] || return 1 ;;
        test_fmt.sh|test_lint.sh|test_test_runner.sh)
            [ "$last" = "$summary, $((seen_PASS + seen_FAIL)) total" ] || return 1 ;;
        *) [ "$last" = "$summary" ] || return 1 ;;
    esac
    # Only these two children return a count rather than 1.
    case "$3" in
        test_lint.sh|test_test_runner.sh) [ "$2" -lt 126 ] && [ "$2" -eq "$seen_FAIL" ] ;;
        *) [ "$2" -eq 1 ] ;;
    esac
}

# ---- #988: child `.sh` tests gate on exit status, not just markers ----------
# rc_ok (above) fixed exactly this disease for `.eigs` programs: "marker-grep
# alone used to let a crash *after* correct output pass". The ~45 child `.sh`
# tests were still on the marker-only side of that line, because the
# idiomatic call site is
#     FOO_OUTPUT=$(bash "$TESTS_DIR/test_foo.sh" 2>&1)
# and a command substitution keeps the child's stdout while DISCARDING its
# exit status. The section then decided purely on `grep -c "FAIL:"`. So a
# child that printed two PASS: lines and then segfaulted reported a passing
# section, and a child that did not exist at all (127) reported
# "0/0 passed, 0 failed" — also a pass. Reproduced at 139, 127 and 1.
#
# The bash function propagates status and emits a synthetic FAIL marker
# when a child does not complete. Sections that count individual checks
# name their final tally with CHILD_TALLY. A matching tally with failures
# already accounts for the nonzero exit (#2382). A bare FAIL line alone
# cannot distinguish that case from a crash before the last check.
#
# The ledger is a FILE, not a variable: the increment happens inside the
# caller's command substitution, i.e. in a subshell, so a shell variable would
# be discarded along with everything else the subshell touched — the same
# class of loss this whole section is about.
#
# The second half of the bar — "a section that executes zero checks must not
# report itself as passing" — is NOT covered by exit status: a child can exit
# 0 having done nothing, and `[42] CLI & REPL` then prints
# "PASS: all 0 CLI checks" and contributes 0 to TOTAL, so even the RESULTS
# line looks untouched. For the `test_*.sh` population (46 of 48 follow the
# marker convention) the child's output is therefore captured and a run with
# NO markers at all is failed as vacuous. Capture is confined to that
# population deliberately: the `tools/*.sh` gates print their own prose, and
# buffering their output would change what a reader sees for no gain.
#
# Two side effects of capturing, stated because they are real and small:
# `$(...)` strips trailing newlines (one is added back, so a child ending in
# several blank lines loses them), and a captured child's stderr now reaches
# the caller BEFORE its stdout rather than interleaved. Neither changes marker
# counting, which is what every section decides on; both would matter to a
# section that parsed output by line position, and none does.
#
# tools/child_exit_check.sh is the drift gate. Note it must check that `bash`
# is the COMMAND WORD, not merely that no known-bad spelling appears: this is
# a shell FUNCTION, so `env bash …`, `timeout 60 bash …` or `$EIGS_TMO bash …`
# exec the real binary and silently leave the mechanism entirely — while still
# looking like ordinary call sites.
#
# There is NO expect-nonzero exemption, because nothing needs one: the only
# deliberately-aborting child in the suite is section [99f]'s fingerprint
# self-test, and it runs `bash -c '...'` (an inline program, not a script
# file), which this function does not account for. If a future site genuinely
# needs to exit nonzero on purpose, it gets an exemption WITH its reason then.
CHILD_LEDGER="${CHILD_LEDGER:-$(mktemp "${TMPDIR:-/tmp}/eigs_child_ledger.XXXXXX")}"
export CHILD_LEDGER
: > "$CHILD_LEDGER"
# The suite has several `exit 1` paths before [99p] (the mid-run-rebuild abort
# among them) and can be interrupted; without this the ledger leaks one file
# per aborted run. The runner has no other EXIT trap — `trap ... EXIT` REPLACES
# rather than accumulates, so if one is ever added it must call this too. (The
# ERR trap installed before [0] is a different signal; see #2303 below.)
trap 'rm -f "${CHILD_LEDGER:-}" "$CHILD_LEDGER.skips" "${UNDEFINED_COMMAND_LEDGER:-}"; suite_diagnostic_cleanup; jit_fixture_cleanup' EXIT
# A command that does not exist fails its section (hq#58). In statement
# position bash only prints "x: command not found", sets $? = 127 and runs the
# next line, so [1a7]'s `run_test ...` (a helper defined nowhere) skipped its
# 19 sandbox asserts in every lane while the section printed PASS. bash runs
# this hook in a subshell, so it cannot bump FAIL; it appends to a per-run file
# (never inherited: this run's rows only) and __eigs_section_close fails the
# section that left a row there. Only bare names bash looks up on PATH reach
# it. A launcher (`timeout`, `env`, `$EIGS_TMO`) execs the name and never asks,
# and a name with a slash (`./x.sh`, `"$TESTS_DIR/x.sh"`) that does not exist
# is "No such file or directory", rc 127, with no hook call: both still fail
# open unless their rc is checked. The hook needs bash >= 4: on the macOS
# lane's bash 3.2 it never fires. Both holes are closed by the ERR trap below
# (__eigs_unchecked_status, #2303/#2304); the hook stays because it also sees
# a bare undefined name inside a function or a command substitution, where
# the trap does not run.
UNDEFINED_COMMAND_LEDGER=$(mktemp "${TMPDIR:-/tmp}/eigs_undefined_cmds.XXXXXX") || exit 1
UNDEFINED_COMMAND_SEEN=0
command_not_found_handle() {
    builtin printf '%s\t%s\t%s\n' "$__EIGS_STEP" "${__EIGS_SEC_LABEL:-(no section)}" "$1" >> "$UNDEFINED_COMMAND_LEDGER"
    builtin printf '%s: command not found (in section %s)\n' "$1" "${__EIGS_SEC_LABEL:-(none)}" >&2
    return 127
}
__eigs_undefined_commands_tally() {
    local rows
    [ -s "$UNDEFINED_COMMAND_LEDGER" ] || return 0
    rows=$(wc -l < "$UNDEFINED_COMMAND_LEDGER" | tr -d ' ')
    [ "$rows" -gt "$UNDEFINED_COMMAND_SEEN" ] || return 0
    sed -n "$((UNDEFINED_COMMAND_SEEN + 1)),\$p" "$UNDEFINED_COMMAND_LEDGER" |
        while IFS=$'\t' read -r __uc_step __uc_section __uc_name; do
            builtin printf '  FAIL: %s ran a command that does not exist: %s (exit 127; its checks did not run)\n' \
                "$__uc_section" "$__uc_name"
        done
    FAIL=$((FAIL + rows - UNDEFINED_COMMAND_SEEN)); TOTAL=$((TOTAL + rows - UNDEFINED_COMMAND_SEEN))
    UNDEFINED_COMMAND_SEEN=$rows
}
# An unchecked exit status of 126 or 127 fails the section that is running
# (#2303, #2304). Those two codes mean the shell could not run the command at
# all: a path that does not exist, a launcher (`timeout 30 x`, `env x`) whose
# target does not exist, a file that is not executable, or, on bash 3.2 where
# command_not_found_handle never runs, a bare undefined name. Either way the
# checks after it did not run, and only `$?` says so. "Unchecked" is bash's
# own rule for ERR (not an if/while condition, not before && or ||, not
# negated), plus one rule of ours for an assignment, which is how a capture's
# status is taken (#2322): `X=$(cmd); rc=$?`, or `X=$(cmd)` with `rc=$?` as
# the next statement, is checked. An assignment that ends 126/127 is judged
# before the next command by DEBUG. The read is judged on that command's
# text, so a read only inside a function or subshell is not recognized.
# ERR runs at section level only (no errtrace), and DEBUG runs before
# simple commands, including ERR's action. Its event number distinguishes
# the hook and trap reporting the same failure, and an eval replay, from
# two separate failures even on the same line.
#
# On bash 3.2 a ( ... ) command gets neither DEBUG nor ERR in the parent.
# Its final status is visible at the next simple command. Adjacent subshells
# without a simple command between them expose only the last status. A
# pipeline followed immediately by a subshell can similarly lose PIPESTATUS.
# Neither case is a reason to set pipefail: it changes checked pipelines'
# verdicts when grep -q exits early (#1122).
__eigs_status_fail() {   # <section label> <command text> <status>
    FAIL=$((FAIL + 1)); TOTAL=$((TOTAL + 1))
    builtin printf '  FAIL: %s ran a command that could not run: %s (exit %s, status unchecked; its checks did not run)\n' \
        "$1" "$2" "$3"
}
__eigs_deferred_status() {   # <the next command's text>: the pending judgement
    case "$1" in
        "$__EIGS_DEFER_CMD"|*__eigs_*) ;;   # runner seams and trap actions (bash 3.2 shows the stale text) are not reads
        *'$?'*|*'${?}'*) return 0 ;;
    esac
    __eigs_status_fail "$__EIGS_DEFER_LABEL" "$__EIGS_DEFER_CMD" "$__EIGS_DEFER_STATUS"
}
# #2788. DEBUG sees the pipeline's status vector even if the last stage
# succeeded. Bash 3.2 also leaves a bare subshell's status there, without
# delivering ERR. Only on 126/127, use the suite lexer to tell a standalone
# statement from a checked one. Read the running plan or sourced fragment
# verbatim, never re-evaluate any part of a command.
__eigs_compound_status() {   # status, next line, kind, number of stages
    local status=$1 end=$2 cmd
    cmd=$(python3 - "$TESTS_DIR/../tools" "$__EIGS_PREV_FILE" "$__EIGS_PREV_LINE" \
        "$end" "$3" "$4" "${__EIGS_LINE_COMMANDS[@]}" <<'PY'
from pathlib import Path
import sys
sys.path.insert(0, sys.argv[1])
from _shell_tokens import ShellLexError, simple_commands, tokenize
text = Path(sys.argv[2]).read_text() + "\n"
start, end = map(int, sys.argv[3:5])
pipeline = sys.argv[5] == "pipeline"
width = int(sys.argv[6])

def words(tokens):
    return [tuple(w.text for w in cmd if w.role != "reserved") for cmd in simple_commands(tokens)]

# DEBUG emits actual simple commands, without reserved words, with the exit
# status at their entry. A short-circuited branch contributes no events.
events = []
if pipeline:
    for event in sys.argv[7:]:
        status, _, command = event.partition(":")
        try:
            parsed = words(tokenize(command))
        except ShellLexError:
            parsed = []
        events.append((int(status), parsed[0] if parsed else ()))
cursor = 0
before = ""
group = []
checks = 0
candidate = ""
for t in tokenize(text):
    if t.line > max(start, end):
        break
    # A condition list may span several lines or a chain of commands.
    if t.role == "reserved":
        if t.text in ("if", "elif", "while", "until"):
            checks += 1
        elif t.text in ("then", "do") and checks:
            checks -= 1
        if t.text in ("then", "do", "else", "{"):
            group = []
            continue
    if t.kind == "newline" and group and group[-1].text in ("|", "|&"):
        continue
    if t.kind == "newline" or (t.kind == "op" and t.text in (";", ";;", "&&", "||", "&")):
        if group:
            stages = 1 + sum(w.kind == "op" and w.text in ("|", "|&") for w in group)
            if pipeline:
                on_line = group[0].line <= start <= group[-1].line
                match = on_line and stages == width
                executed = False
                if on_line and cursor < len(events):
                    rc = events[cursor][0]
                    skipped = (before == "&&" and rc != 0) or (before == "||" and rc == 0)
                    if not skipped and words(group) == [w for _, w in events[cursor:cursor+stages]]:
                        cursor += stages
                        executed = cursor == len(events)
            else:
                match = group[0].line >= start and group[0].text == "(" and any(w.text == ")" for w in group)
            guarded = checks or t.text in ("&&", "||", "&") or any(w.role == "reserved" and w.text == "!" for w in group)
            if match:
                candidate = "checked" if guarded else " ".join(text[group[0].start:group[-1].end].splitlines())
                if pipeline and executed:
                    break
        before = t.text
        group = []
    else:
        group.append(t)
print(candidate)
PY
    ) || { builtin printf '  FAIL: cannot inspect status at %s:%s\n' "$__EIGS_PREV_FILE" "$__EIGS_PREV_LINE"; exit 1; }
    # Do not mark a stale vector as the result of the new pipeline: its
    # width can differ, and the new pipeline has not finished yet.
    case "$cmd" in ''|*__eigs_chunk_status*) return 0 ;; esac
    if [ "$3" = pipeline ]; then __EIGS_PIPE_STEP=$__EIGS_STEP; fi
    [ "$cmd" != checked ] || return 0
    __eigs_hook_reported "$((__EIGS_STEP - $4 + 1))" || __eigs_status_fail "${__EIGS_SEC_LABEL:-(no section)}" "$cmd" "$status"
}
# A hook inherits the DEBUG sequence number of the statement that launched
# it. Match that event (or a stage of this pipeline), not the spelling of a
# command: a variable-named command and the expanded name can differ.
__eigs_hook_reported() {
    local seen=$UNDEFINED_COMMAND_SEEN row
    __eigs_undefined_commands_tally
    [ "$UNDEFINED_COMMAND_SEEN" -gt "$seen" ] || return 1
    row=$(tail -n 1 "$UNDEFINED_COMMAND_LEDGER")
    [ "${row%%$'\t'*}" -ge "$1" ]
}
__eigs_before_command() {
    local cmd=$1 file=$2 line=$3 previous=$4 i
    shift 4
    # Inherit DEBUG across the source boundary only, never into helpers.
    if [ "$file" != "$0" ] && [[ $- == *T* ]]; then set +T; fi
    if [ -n "$__EIGS_DEFER_CMD" ]; then
        __eigs_deferred_status "$cmd"
        __EIGS_DEFER_CMD=
    fi
    # If the last stage exits 126/127, ERR owns this failure. Let it
    # tally the hook row once even if an earlier stage failed too.
    if [ "$#" -gt 1 ] && [ "${!#}" != 126 ] && [ "${!#}" != 127 ]; then
        # Bash 5 keeps the previous pipeline's vector throughout the next
        # pipeline's setup. Don't consume it again at each stage.
        for ((i=1; i<$#; i++)); do
            case "${!i}" in
                126|127)
                    if [ "$__EIGS_STEP" -gt "$__EIGS_ERR_STEP" ] &&
                       [ "$((__EIGS_STEP - __EIGS_PIPE_STEP))" -ge "$#" ]; then
                        __eigs_compound_status "${!i}" "$line" pipeline "$#"
                    fi
                    break ;;
            esac
        done
    elif [ "$#" -eq 1 ] && [ "${BASH_VERSINFO[0]}" -eq 3 ] &&
         { [ "$line" != "$__EIGS_PREV_LINE" ] || [ "$cmd" != "$__EIGS_PREV_CMD" ]; }; then
        case "$1" in 126|127) __eigs_compound_status "$1" "$line" subshell 1 ;; esac
    fi
    if [ "$file" = "$0" ]; then file=$__EIGS_RUNNER; fi
    # Keep only the current line. A one-line loop can revisit it indefinitely.
    if [ "$line" != "$__EIGS_PREV_LINE" ] || [ "$file" != "$__EIGS_PREV_FILE" ] ||
       [ "${#__EIGS_LINE_COMMANDS[@]}" -ge 128 ]; then
        __EIGS_LINE_COMMANDS=()
    fi
    __EIGS_LINE_COMMANDS+=("$previous:$cmd")
    __EIGS_PREV_FILE=$file; __EIGS_PREV_LINE=$line; __EIGS_PREV_CMD=$cmd
    __EIGS_STEP=$((__EIGS_STEP + 1))
}
__eigs_unchecked_status() {   # <status> <command text> <BASH_SOURCE depth>
    # The ERR action itself gets a DEBUG event. With no intervening
    # command eval reports the inner status again (on bash 3.2 also
    # "command", with the prior handler's last BASH_COMMAND).
    local previous=$__EIGS_ERR_STEP lhs
    __EIGS_ERR_STEP=$__EIGS_STEP
    case "$1" in 126|127) ;; *) return 0 ;; esac
    if [ "$((__EIGS_STEP - previous))" -eq 1 ]; then
        [ "${BASH_VERSINFO[0]}" -eq 3 ] && return 0
        case "$2" in eval\ *) return 0 ;; esac
    fi
    [ "${__EIGS_SOURCING_FRAGMENT:-0}" = 1 ] && [ "$3" -le 1 ] && return 0
    case "$2" in *__eigs_chunk_status*) return 0 ;; esac
    # DEBUG already stepped once for the ERR action.
    __eigs_hook_reported "$((__EIGS_STEP - 1))" && return 0
    lhs=${2%%=*}; lhs=${lhs%+}; lhs=${lhs%%\[*}
    case "$2" in *=*) ;; *) lhs=- ;; esac
    case "$lhs" in
        ''|[0-9]*|*[!A-Za-z0-9_]*) __eigs_status_fail "${__EIGS_SEC_LABEL:-(no section)}" "$2" "$1" ;;
        *)  # An assignment: judge it at the next command.
            __EIGS_DEFER_LABEL=${__EIGS_SEC_LABEL:-(no section)}; __EIGS_DEFER_CMD=$2; __EIGS_DEFER_STATUS=$1
            ;;
    esac
}
bash() {
    # Resolve the script path first: it decides whether this invocation is
    # accounted for at all, and whether its output must be captured.
    local __a __what="" __skipnext=0
    for __a in "$@"; do
        if [ "$__skipnext" = "1" ]; then __skipnext=0; continue; fi
        case "$__a" in
            -c) __what=""; break ;;
            # Options that CONSUME the next word; without this the value is
            # mistaken for the script path and a real child escapes accounting
            # (`bash -o pipefail t.sh` bound __what=pipefail).
            -o|-O|--rcfile|--init-file) __skipnext=1 ;;
            --) __skipnext=0 ;;
            -*) ;;
            *) __what="$__a"; break ;;
        esac
    done
    case "$__what" in
        *.sh) ;;
        *) command bash "$@"; return $? ;;
    esac

    local __base="${__what##*/}"
    local __rc __out=""
    case "$__base" in
        test_*)
            # Capture so the vacuity rule can see the markers, then replay
            # verbatim so every existing call site is unaffected.
            __out=$(command bash "$@")
            __rc=$?
            [ -n "$__out" ] && printf '%s\n' "$__out"
            ;;
        *)
            command bash "$@"
            __rc=$?
            ;;
    esac

    if [ "$__rc" -ne 0 ]; then
        if [ -n "${CHILD_TALLY:-}" ] && child_reported_failure "$__out" "$__rc" "$__base"; then
            return "$__rc"
        fi
        local __why="exited $__rc"
        [ ! -f "$__what" ] && __why="is missing (exit $__rc)"
        echo "  FAIL: $__base $__why without completing — section verdict is not trustworthy (#988)"
        printf '%s\t%s\n' "$__rc" "$__what" >> "$CHILD_LEDGER"
        return $__rc
    fi

    # Exit 0 — but did it actually check anything? A section reporting
    # "all 0 checks" as a pass is the other half of #988.
    case "$__base" in
        test_*)
            # A marker starts a line. Prose quoting PASS: is not a check.
            # Use here-strings to avoid a broken pipe under bash 3.2 (#1298).
            local __checks=0 __mode=""
            if grep -qE '^(  )?(PASS|FAIL):' <<< "$__out"; then __checks=1; fi
            if [[ "$__out" == *SKIP:* ]] && grep -qE '^(  )?SKIP:' <<< "$__out"; then
                __mode=$(awk -F'[|]' -v child="$__base" '
                    $1 == child && NF == 3 && $3 ~ /[^[:space:]]/ { print $2 }
                ' "$TESTS_DIR/child_skips.txt") || __mode=""
                case "$__mode:$__checks" in
                    route:1|partial:1) return 0 ;;
                    route:0)
                        # Only the parent relay can count this outcome.
                        if printf '%s %s\n' "$SKIPPED" "$__base" >> "$CHILD_LEDGER.skips"; then return 0; fi
                        ;;
                esac
                echo "  FAIL: $__base reported an unapproved skip (see tests/child_skips.txt, #2318)"
                printf '%s\t%s\n' "skip" "$__what" >> "$CHILD_LEDGER"
                return 1
            elif [ "$__checks" -eq 0 ]; then
                echo "  FAIL: $__base exited 0 but reported no checks at all — a section cannot pass on zero checks (#988)"
                printf '%s\t%s\n' "vacuous" "$__what" >> "$CHILD_LEDGER"
                return 1
            fi
            ;;
    esac
    return 0
}

check() {
    TOTAL=$((TOTAL + 1))
    local test_name="$1"
    local actual="$2"
    local expected="$3"
    if [ "$actual" = "$expected" ]; then
        echo "  PASS: $test_name"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: $test_name (got '$actual', expected '$expected')"
        FAIL=$((FAIL + 1))
    fi
}

# Run rc_ok in the section's shell so a tolerated exit updates LEAKED.
# An optional fourth argument requires an exact output line as well.
check_program_status() {
    local result=ok
    if ! rc_ok "$2" "$3"; then
        result="rc=$2, sanitizer=$(lsan_classify_name "$3")"
    elif [ "$#" -eq 4 ] && ! grep -qxF -- "$4" <<< "$3"; then
        result="missing marker: $4"
    fi
    check "$1" "$result" "ok"
}

check_numeric() {
    TOTAL=$((TOTAL + 1))
    local test_name="$1"
    local actual="$2"
    local min="$3"
    local max="$4"
    if [ -z "$actual" ]; then
        echo "  FAIL: $test_name (empty value)"
        FAIL=$((FAIL + 1))
        return
    fi
    local in_range
    in_range=$(python3 -c "import sys; v=float(sys.argv[1]); lo=float(sys.argv[2]); hi=float(sys.argv[3]); print(1 if lo <= v <= hi else 0)" "$actual" "$min" "$max" 2>/dev/null || echo "0")
    if [ "$in_range" = "1" ]; then
        echo "  PASS: $test_name ($actual in [$min, $max])"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: $test_name ($actual not in [$min, $max])"
        FAIL=$((FAIL + 1))
    fi
}

# Derive a suite block's internal check count from its own output.  A child that
# does not report a count is one suite-level result; no literal fallback is kept
# in this runner (#1430).
derive_count() {
    local out="$1" label="${2:-}" n
    n=$(printf '%s\n' "$out" | sed -n 's/.*Tests: \([0-9][0-9]*\).*/\1/p' | tail -1)
    if [ -n "$n" ]; then
        printf '%s' "$n"
    else
        printf '1'
        [ -n "$label" ] && echo "  NOTE(#654): $label produced no 'Tests: N' count line; tally uses one suite result" >&2
    fi
}

# Run a self-checking .eigs suite file.  Each invocation contributes one
# suite-level result; assertion totals remain owned by the child (#1430).
check_eigs_suite() {
    local test_name="$1"
    local file="$2"
    local marker="$3" witness="${4:-}"
    local out rc n=1 program
    if [ -n "$witness" ]; then
        local -x EIGS_JIT_HOT=1
    fi
    # Absolute operands expose subdirectory fixtures to invocation discovery;
    # existing test basenames retain their original tests-relative resolution.
    case "$file" in /*) program="$file" ;; *) program="../tests/$file" ;; esac
    # Guard #681: abort if the binary was rebuilt while a previous block ran.
    check_binary_fingerprint
    # Use the same canonical run conditions as the differential runners.
    # In particular, strict-contract fixtures opt in after R2.2's mode change.
    out=$(suite_program_run "$file" $EIGS_TMO ./eigenscript "$program" </dev/null 2>&1); rc=$?
    TOTAL=$((TOTAL + n))
    if [ "$rc" = "124" ]; then
        # rc=124 is the runaway guard (GNU/gtimeout both use it): the test file
        # never terminated. Name the block so the failure points at the culprit
        # instead of folding into the generic rc path — and let the suite continue.
        FAIL=$((FAIL + n))
        echo "  FAIL: $test_name (timed out after ${EIGS_TEST_TIMEOUT}s — runaway in $file)"
    elif rc_ok "$rc" "$out" && echo "$out" | grep -q "$marker" &&
         { [ -z "$witness" ] || [ "$JIT_BACKEND" = jit-backend=none ] ||
           jit_fixture_witness "$witness" <<< "$out"; }; then
        PASS=$((PASS + n))
        echo "  PASS: $test_name"
    else
        FAIL=$((FAIL + n))
        echo "  FAIL: $test_name (rc=$rc)"
        printf '%s\n' "$out" | eigs_failure_output
    fi
}

# The binary's own answer decides the JIT expectations (#2504). A probe that
# fails is one counted FAIL, never the end of the run: a gate's plant may wrap
# the binary to exit nonzero on every call (test_san_report_sweep_2306.sh), and
# the sections still owe their rows. A failed probe keeps every native
# expectation required (the x86-64 value), so no JIT row turns into n/a or SKIP.
JIT_BACKEND=$(./eigenscript --build-info 2>/dev/null); JIT_BACKEND_RC=$?
case "$JIT_BACKEND_RC:$JIT_BACKEND" in
    0:jit-backend=x86-64|0:jit-backend=none) ;;
    *) TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
       echo "  FAIL: --build-info probe (rc=$JIT_BACKEND_RC, output: ${JIT_BACKEND:-none}); JIT native expectations stay required"
       JIT_BACKEND=jit-backend=x86-64 ;;
esac
[ "$JIT_BACKEND" != jit-backend=none ] || echo "JIT native expectations: n/a (no backend)"
# A JIT/OSR row that compiled nothing measured the interpreter ([0b], [0g]).
lar_jit_witness() {   # lar_jit_witness <tier> <output>: prints ok | none
    if [ "$1" = "EIGS_JIT_OFF=1" ] || [ "$JIT_BACKEND" = jit-backend=none ] ||
       grep -qE '^\[jit\] scanned=[0-9]+ compiled=[1-9]' <<< "$2"; then echo ok; else echo none; fi
}

echo "============================================"
echo "  EigenScript Gen 0 Compliance Test Suite"
echo "============================================"
echo ""

# Record the binary fingerprint at suite start; every section seam re-checks it.
record_binary_fingerprint
# From here on an unchecked 126/127 fails its section (#2303/#2304; above).
__EIGS_DEFER_CMD= __EIGS_PREV_CMD= __EIGS_PREV_LINE=0 __EIGS_STEP=0 __EIGS_ERR_STEP=-1 __EIGS_PIPE_STEP=-1
__EIGS_LINE_COMMANDS=()
trap '__eigs_before_command "$BASH_COMMAND" "${BASH_SOURCE[0]}" "$LINENO" "$?" "${PIPESTATUS[@]}"' DEBUG
trap '__eigs_unchecked_status "$?" "$BASH_COMMAND" "${#BASH_SOURCE[@]}"' ERR

echo "[0] Opcode ABI Guard"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
OP_ABI_OUT=$(${CC:-gcc} -std=c11 $WERROR_FLAGS -I. \
    -DEIGENSCRIPT_EXT_HTTP=0 \
    -DEIGENSCRIPT_EXT_DB=0 \
    -c ../tests/test_opcode_abi.c -o /tmp/eigs_opcode_abi.o 2>&1)
OP_ABI_RC=$?
if [ "$OP_ABI_RC" = "0" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: opcode numeric ABI unchanged"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: opcode numeric ABI changed"
    echo "$OP_ABI_OUT" | head -8
fi

# #964: descriptor strings are untrusted input and must be reclaimed at the
# sandbox-run boundary. This focused C test is part of the normal runner (and
# has its own Makefile target) so the retention assertion cannot disappear
# into a fork-only/manual probe.
echo "[0a] Sandbox descriptor intern lifetime"
check_binary_fingerprint
SANDBOX_INTERN_BUILD=$(make --no-print-directory -C .. sandbox-intern-test 2>&1)
SANDBOX_INTERN_BUILD_RC=$?
if [ "$SANDBOX_INTERN_BUILD_RC" -ne 0 ]; then
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: sandbox intern lifetime test build (rc=$SANDBOX_INTERN_BUILD_RC)"
    echo "$SANDBOX_INTERN_BUILD" | tail -12
else
    SANDBOX_INTERN_OUT=$(../build/release/test_sandbox_intern_lifetime 2>&1)
    SANDBOX_INTERN_RC=$?
    TOTAL=$((TOTAL + 1))
    if [ "$SANDBOX_INTERN_RC" -eq 0 ]; then
        PASS=$((PASS + 1))
        echo "  PASS: sandbox descriptor intern lifetime"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: sandbox descriptor intern lifetime (rc=$SANDBOX_INTERN_RC)"
    fi
    echo "$SANDBOX_INTERN_OUT"
fi
echo ""

# #1082: a builtin's line-0 raise with no live VM frame must report the trace
# stamp (the AOT's per-statement line), not 0. C-level because the shape --
# rt_error outside any interpreter frame -- has no .eigs spelling. #1434: the
# same binary runs an eval-defined sort_by key from C, so it runs per tier.
echo "[0b] Error location fallback outside a VM frame (#1082, #1434)"
check_binary_fingerprint
ERRLINE_BUILD=$(make --no-print-directory -C .. errline-test 2>&1)
ERRLINE_BUILD_RC=$?
if [ "$ERRLINE_BUILD_RC" -ne 0 ]; then
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: error-line fallback test build (rc=$ERRLINE_BUILD_RC)"
    echo "$ERRLINE_BUILD" | tail -12
else
  EL_WANT=$(grep -c '^ *check(' ../tests/test_error_line_fallback.c)   # every check must report
  # Before the strict flag was split a fresh state was all-off.  Exercise that
  # historical state in every execution tier as well as the new default.
  for EL_TIER in "JIT" "EIGS_JIT_OFF=1" "EIGS_JIT_OSR_THRESHOLD=1"; do
   for EL_STRICT in default all-off; do
    EL_ENV="EIGS_JIT_STATS=1"; EL_ARG=""; EL_WITNESS="$EL_TIER"
    [ "$EL_TIER" = JIT ] || EL_ENV="$EL_ENV $EL_TIER"
    [ "$EL_STRICT" = default ] || EL_ENV="$EL_ENV EIGS_STRICT=0"
    EL_LABEL="$EL_TIER $EL_STRICT"
    EL_TAPE=$(mktemp /tmp/eigs_errline_XXXXXX.tape); rm -f "$EL_TAPE"
    ERRLINE_OUT=$($EIGS_TMO env $EL_ENV EIGS_TRACE="$EL_TAPE" ../build/release/test_error_line_fallback $EL_ARG 2>&1)
    ERRLINE_RC=$?
    # #1434: `eigs step` files the store after the callbacks under the same
    # line live history does (the test prints the live line; its tape stop 95
    # follows the store).
    EL_LIVE=$(sed -n 's/^LIVE: errline_1434=2 line \([0-9]*\)$/\1/p' <<< "$ERRLINE_OUT")
    # The stepper's own exit is read before its output is filtered (#2322).
    EL_STEP_OUT=$(printf 'j 95\nt errline_1434\nq\n' | $EIGS_TMO ./eigenscript --step "$EL_TAPE" 2>&1); EL_STEP_RC=$?
    EL_STEP=$(sed -n 's/^  #[0-9]* *line \([0-9]*\) *2[.]0 .*/\1/p' <<< "$EL_STEP_OUT")
    rm -f "$EL_TAPE"
    TOTAL=$((TOTAL + 1))
    if [ -n "$EL_LIVE" ] && [ "$EL_LIVE" = "$EL_STEP" ] && rc_ok "$EL_STEP_RC" "$EL_STEP_OUT"; then
        PASS=$((PASS + 1)); echo "  PASS: tape stepper and live history file the store under line $EL_LIVE ($EL_TIER)"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: tape stepper says line '$EL_STEP' (rc=$EL_STEP_RC), live history '$EL_LIVE' ($EL_TIER)"
    fi
    EL_PASS=$(echo "$ERRLINE_OUT" | grep -c "^PASS:" || true)
    EL_FAIL=$(echo "$ERRLINE_OUT" | grep -c "^FAIL:" || true)
    TOTAL=$((TOTAL + EL_PASS + EL_FAIL + 1))
    PASS=$((PASS + EL_PASS))
    FAIL=$((FAIL + EL_FAIL))
    if [ "$(lar_jit_witness "$EL_WITNESS" "$ERRLINE_OUT")" != ok ]; then
        FAIL=$((FAIL + 1)); echo "  FAIL: error-line fallback ($EL_LABEL): compiled nothing, so it measured the interpreter"
    elif [ "$ERRLINE_RC" -eq 0 ] && [ "$EL_FAIL" -eq 0 ] && [ "$EL_PASS" -eq "$EL_WANT" ] && [ "$EL_WANT" -gt 0 ]; then
        PASS=$((PASS + 1)); echo "  PASS: all $EL_PASS error-line fallback checks ($EL_LABEL)"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: error-line fallback ($EL_LABEL, rc=$ERRLINE_RC, $EL_PASS/$EL_WANT passed)"
        echo "$ERRLINE_OUT" | grep "^FAIL:"
    fi
   done
  done
fi
echo ""

echo "[0f] Embed observer contract (#1038/#1028)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/test_embed_observer.sh"; then
    PASS=$((PASS + 1))
    echo "  PASS: embed observer contract"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: embed observer contract"
fi
echo ""

echo "[0d] sandbox_run policy errors stay contained (#1426)"
check_binary_fingerprint
suite_capture_diagnostic host-frame $EIGS_TMO ./eigenscript ../tests/test_host_frame_line.eigs || exit 1
HFL_OUT=$SUITE_DIAGNOSTIC_OUT; HFL_RC=$SUITE_DIAGNOSTIC_RC
HFL_ERR=$SUITE_DIAGNOSTIC_ERR
TOTAL=$((TOTAL + 1))
if [ "$HFL_RC" -eq 0 ] && [ "$HFL_OUT" = "[false, false]" ] && [ -z "$HFL_ERR" ]; then
    PASS=$((PASS + 1)); echo "  PASS: sandbox policy errors return ok=false without stderr"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: sandbox policy error containment (rc=$HFL_RC, stdout=$HFL_OUT)"
    [ -n "$HFL_ERR" ] && echo "$HFL_ERR"
fi
echo ""

echo "[0g] After a call returns, a raise reports the caller's line (#1424)"
check_binary_fingerprint
# Pre-fix every e.line row in test_line_after_return.eigs and both uncaught
# headers named a line inside the callee (CASE(RETURN) and the JIT return
# helpers left the callee's current_line in place). Each tier is its own row:
# default JIT, interpreter, forced OSR. All three programs are hot (6001 calls
# or iterations, past the JIT entry and OSR thresholds; the fixtures return
# through RETURN and, in line_after_return_null, RETURN_NULL, since only the
# last return before a raise decides its line), and on x86_64 EVERY
# JIT/OSR row must show compiled thunks (lar_jit_witness, the one predicate):
# a row that compiled nothing measured the interpreter and FAILS by name.
# #1434: line_after_callback_halt's callback prints its own swallowed error
# first (#1426), with the same frame lines, so a fixture's frame lines are
# matched only from its header line onward.
for LAR_TIER in "JIT" "EIGS_JIT_OFF=1" "EIGS_JIT_OSR_THRESHOLD=1"; do
    LAR_ENV="EIGS_JIT_STATS=1"; [ "$LAR_TIER" = JIT ] || LAR_ENV="$LAR_ENV $LAR_TIER"
    LAR_OUT=$(suite_program_run test_line_after_return.eigs $EIGS_TMO env $LAR_ENV ./eigenscript ../tests/test_line_after_return.eigs </dev/null 2>&1); LAR_RC=$?
    TOTAL=$((TOTAL + 1))
    LAR_JIT=$(lar_jit_witness "$LAR_TIER" "$LAR_OUT")
    if [ "$LAR_JIT" != ok ]; then
        FAIL=$((FAIL + 1)); echo "  FAIL: e.line after a return ($LAR_TIER): compiled nothing, so it measured the interpreter"
    elif rc_ok "$LAR_RC" "$LAR_OUT" && grep -q "All tests passed" <<< "$LAR_OUT"; then
        PASS=$((PASS + 1)); echo "  PASS: e.line after a return ($LAR_TIER)"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: e.line after a return ($LAR_TIER, rc=$LAR_RC)"
        printf '%s\n' "$LAR_OUT" | eigs_failure_output
    fi
    for LAR_FX in "line_after_return_module.eigs:Error ../tests/line_after_return_module.eigs:10:|  at <module> (../tests/line_after_return_module.eigs:10)" \
                  "line_after_return_fn.eigs:Error ../tests/line_after_return_fn.eigs:11:|  at outer (../tests/line_after_return_fn.eigs:11)|  at <module> (../tests/line_after_return_fn.eigs:15)" \
                  "line_after_return_null.eigs:Error ../tests/line_after_return_null.eigs:13:|  at hot_null (../tests/line_after_return_null.eigs:13)|  at <module> (../tests/line_after_return_null.eigs:20)" \
                  "line_after_callback_halt.eigs:Error ../tests/line_after_callback_halt.eigs:9:|  at hot_sb (../tests/line_after_callback_halt.eigs:9)|  at <module> (../tests/line_after_callback_halt.eigs:15)"; do
        LAR_FILE=${LAR_FX%%:*}; LAR_WANT=${LAR_FX#*:}
        LAR_OUT=$($EIGS_TMO env $LAR_ENV ./eigenscript "../tests/$LAR_FILE" </dev/null 2>&1); LAR_RC=$?
        LAR_MISS=""
        LAR_REST="$LAR_WANT|"
        LAR_TAIL=$(printf '%s\n' "$LAR_OUT" | sed 's/: .*/:/' | awk -v h="${LAR_WANT%%|*}" 'f || $0 == h { f = 1; print }')
        while [ -n "$LAR_REST" ]; do
            LAR_LINE=${LAR_REST%%|*}; LAR_REST=${LAR_REST#*|}
            grep -qxF -- "$LAR_LINE" <<< "$LAR_TAIL" || LAR_MISS="$LAR_MISS [$LAR_LINE]"
        done
        TOTAL=$((TOTAL + 1))
        LAR_JIT=$(lar_jit_witness "$LAR_TIER" "$LAR_OUT")
        if [ "$LAR_JIT" != ok ]; then
            FAIL=$((FAIL + 1)); echo "  FAIL: $LAR_FILE ($LAR_TIER): compiled nothing, so it measured the interpreter"
        elif rc_expect 1 "$LAR_RC" "$LAR_OUT" && [ -z "$LAR_MISS" ]; then
            PASS=$((PASS + 1)); echo "  PASS: uncaught header + traceback lines, $LAR_FILE ($LAR_TIER)"
        else
            FAIL=$((FAIL + 1)); echo "  FAIL: $LAR_FILE ($LAR_TIER, rc=$LAR_RC) missing:$LAR_MISS"
            printf '%s\n' "$LAR_OUT" | sed 's/^/      /'
        fi
    done
    # #1434: a callback builtin entered after a call RETURNED tapes the
    # statement's line, not the returned callee's (live: `what is x at 15`).
    LAR_TAPE=$(mktemp /tmp/eigs_lar_XXXXXX.tape); rm -f "$LAR_TAPE"
    LAR_OUT=$($EIGS_TMO env $LAR_ENV EIGS_TRACE="$LAR_TAPE" ./eigenscript ../tests/line_after_callback_tape.eigs </dev/null 2>&1); LAR_RC=$?
    LAR_STEP_OUT=$(printf 'c\njb 9\ns\nq\n' | $EIGS_TMO ./eigenscript --step "$LAR_TAPE" 2>&1); LAR_STEP_RC=$?
    LAR_STEP=$(sed -n 's/^step [0-9]*\/[0-9]* *line \([0-9]*\)$/\1/p' <<< "$LAR_STEP_OUT" | tail -1)
    rm -f "$LAR_TAPE"
    TOTAL=$((TOTAL + 1))
    if [ "$(lar_jit_witness "$LAR_TIER" "$LAR_OUT")" != ok ]; then
        FAIL=$((FAIL + 1)); echo "  FAIL: line_after_callback_tape.eigs ($LAR_TIER): compiled nothing, so it measured the interpreter"
    elif rc_expect 0 "$LAR_RC" "$LAR_OUT" && grep -qx 2 <<< "$LAR_OUT" && [ "$LAR_STEP" = 15 ] \
         && rc_ok "$LAR_STEP_RC" "$LAR_STEP_OUT"; then
        PASS=$((PASS + 1)); echo "  PASS: tape stop after the callbacks is the statement's line 15 ($LAR_TIER)"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: line_after_callback_tape.eigs ($LAR_TIER, rc=$LAR_RC, stepper rc=$LAR_STEP_RC): tape stop '$LAR_STEP', want 15"
        printf '%s\n' "$LAR_OUT" | sed 's/^/      /'
    fi
done
echo ""

# #1319 measurement phase: the opt-in accounting path reports requested-byte
# cumulative/live/peak counters, while the default path remains silent.  This
# is deliberately not a heap-cap test: the owner left enforcement open until
# the corpus-and-consumer measurements select cumulative or live accounting.
echo "[0h] Non-enforcing allocation-accounting instrument (#1319)"
check_binary_fingerprint
ALLOC_STATS_OUT=$(EIGS_ALLOC_STATS=1 ./eigenscript -e 'print of len of range of 1000' 2>&1)
ALLOC_STATS_RC=$?
ALLOC_STATS_LINE=$(printf '%s\n' "$ALLOC_STATS_OUT" | sed -n 's/^eigs-alloc-stats: //p')
ALLOC_CUM=$(printf '%s\n' "$ALLOC_STATS_LINE" | sed -n 's/.*cumulative=\([0-9][0-9]*\).*/\1/p')
ALLOC_LIVE=$(printf '%s\n' "$ALLOC_STATS_LINE" | sed -n 's/.*live=\([0-9][0-9]*\).*/\1/p')
ALLOC_PEAK=$(printf '%s\n' "$ALLOC_STATS_LINE" | sed -n 's/.*peak=\([0-9][0-9]*\).*/\1/p')
ALLOC_OFF_OUT=$(EIGS_ALLOC_STATS=0 ./eigenscript -e 'print of 1' 2>&1)
ALLOC_OFF_OUT_RC=$?
check_program_status "Disabled allocation statistics completed" "$ALLOC_OFF_OUT_RC" "$ALLOC_OFF_OUT"
TOTAL=$((TOTAL + 1))
if [ "$ALLOC_STATS_RC" -eq 0 ] && [ -n "$ALLOC_CUM" ] && [ -n "$ALLOC_LIVE" ] && [ -n "$ALLOC_PEAK" ] && \
   [ "$ALLOC_CUM" -ge "$ALLOC_PEAK" ] && [ "$ALLOC_PEAK" -ge "$ALLOC_LIVE" ] && \
   ! grep -q '^eigs-alloc-stats:' <<< "$ALLOC_OFF_OUT"; then
    PASS=$((PASS + 1)); echo "  PASS: opt-in counters report cumulative >= peak >= live; disabled path is silent"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: allocation-accounting output (rc=$ALLOC_STATS_RC): $ALLOC_STATS_LINE"
fi
echo ""



# #1060: a native function registered with a name reports as a user fn.
# C-level for the same reason as [0b]: only a linked runtime makes one.
echo "[0c] Native-fn identity (#1060)"
check_binary_fingerprint
NATIVEFN_BUILD=$(make --no-print-directory -C .. nativefn-test 2>&1)
NATIVEFN_BUILD_RC=$?
if [ "$NATIVEFN_BUILD_RC" -ne 0 ]; then
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: native-fn identity test build (rc=$NATIVEFN_BUILD_RC)"
    echo "$NATIVEFN_BUILD" | tail -12
else
    NATIVEFN_OUT=$(../build/release/test_native_fn 2>&1)
    NATIVEFN_RC=$?
    NF_PASS=$(echo "$NATIVEFN_OUT" | grep -c "^PASS:" || true)
    NF_FAIL=$(echo "$NATIVEFN_OUT" | grep -c "^FAIL:" || true)
    TOTAL=$((TOTAL + NF_PASS + NF_FAIL))
    PASS=$((PASS + NF_PASS))
    FAIL=$((FAIL + NF_FAIL))
    if [ "$NATIVEFN_RC" -eq 0 ] && [ "$NF_FAIL" -eq 0 ]; then
        echo "  PASS: all $NF_PASS native-fn identity checks"
    else
        echo "  FAIL: native-fn identity (rc=$NATIVEFN_RC)"
        echo "$NATIVEFN_OUT" | grep "^FAIL:"
    fi
fi
echo ""

# Sanitizer-classifier gate (#969/#968). This runs BEFORE the first test block
# on purpose: rc_ok() decides, 72 times below, whether a nonzero exit is a
# tolerable leak or a real failure. When that classification was wrong it was
# wrong SILENTLY — a heap-use-after-free riding along with a leak report was
# counted as a tolerated leak and the run went green. Every PASS printed after
# this point is conditional on this section, so it is checked first.
# The expected check count is PINNED. "At least one check passed" is not a
# floor — it is satisfied by a gate that has been reduced to a single echo, and
# two of the ways this gate shrinks need no source edit at all: without python3
# the differential SKIPs, without a .git dir the tracked-fixture and leavings
# checks SKIP, and a SKIP counts as neither PASS nor FAIL.
#
# A SKIP here is therefore FATAL. Note this is STRICTER than the rest of the
# suite, deliberately and knowingly: sections [89]/[90] merely SKIP when python3
# is absent, so a python3-less machine that previously degraded now fails here.
# That is the intended trade. This classifier decides, 72 times below, whether a
# nonzero exit is a real failure; a machine that cannot verify it cannot be told
# the suite is green. Bump the count only when a check is deliberately added or
# removed.
CLS_EXPECTED_CHECKS=6
CLS_OUTPUT=$(CHILD_TALLY=lsan-classify bash "$TESTS_DIR/test_lsan_classify.sh" 2>&1)
CLS_RC=$?
child_counts CLS "$CLS_OUTPUT"
CLS_SKIP=$(echo "$CLS_OUTPUT" | grep -c "^  SKIP:" || true)
if [ "$CLS_RC" -eq 0 ] && [ "$CLS_FAIL" -eq 0 ] && [ "$CLS_SKIP" -eq 0 ] \
   && [ "$CLS_PASS" -eq "$CLS_EXPECTED_CHECKS" ]; then
    TOTAL=$((TOTAL + CLS_PASS))
    PASS=$((PASS + CLS_PASS))
    echo "  PASS: sanitizer classifier gate ($CLS_PASS checks)"
else
    if [ "$CLS_FAIL" -eq 0 ]; then CLS_FAIL=1; fi
    TOTAL=$((TOTAL + CLS_PASS + CLS_FAIL))
    PASS=$((PASS + CLS_PASS))
    FAIL=$((FAIL + CLS_FAIL))
    echo "  FAIL: sanitizer classifier gate (rc=$CLS_RC, $CLS_PASS/$CLS_EXPECTED_CHECKS passed, $CLS_FAIL failed, $CLS_SKIP skipped)"
    if [ "$CLS_SKIP" -gt 0 ]; then
        echo "    a SKIPped check is missing coverage, not a pass — python3 and git are required here"
    fi
    if [ "$CLS_PASS" -lt "$CLS_EXPECTED_CHECKS" ] && [ "$CLS_RC" -eq 0 ]; then
        echo "    the gate shrank: expected $CLS_EXPECTED_CHECKS checks, it ran $CLS_PASS"
    fi
    echo "$CLS_OUTPUT" | sed 's/^/    /'
fi
echo ""

echo "[1/15] Gen 0 Baseline (basic language features)"
check_binary_fingerprint
# Golden transcript (#1298): the program's output is tests/golden/1_15.*.
golden_begin
./eigenscript ../tests/test_gen0_baseline.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"
GEN0_RC=$?
golden_add "test_gen0_baseline.eigs"
check_program_status "GEN0 program exit status" "$GEN0_RC" "$GOLDEN_STEP_TEXT"
golden_end
echo ""

echo "[2/15] Interrogative Spec Compliance (LLVM IR parity)"
# Golden transcript (#1298): the program's output is tests/golden/2_15.*.
golden_begin
./eigenscript ../tests/test_interrogative_spec.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"
INTERROGATIVE_RC=$?
golden_add "test_interrogative_spec.eigs"
check_program_status "Interrogative program exit status" "$INTERROGATIVE_RC" "$GOLDEN_STEP_TEXT"
golden_end
echo ""

echo "[3/15] Benchmark Interrogative Arithmetic"
BENCH_FILE="../../attached_assets/bench_interrogative_overhead_1771718100198.eigs"
if [ -f "$BENCH_FILE" ]; then
    BENCH=$(./eigenscript "$BENCH_FILE" 2>&1)
    BENCH_RC=$?
    check_program_status "BENCH program completed" "$BENCH_RC" "$BENCH"
    check_numeric "Bench result is numeric" "$BENCH" "1" "1000"
    BENCH2=$(./eigenscript "$BENCH_FILE" 2>&1)
    BENCH2_RC=$?
    check_program_status "BENCH2 program completed" "$BENCH2_RC" "$BENCH2"
    check "Bench deterministic" "$BENCH" "$BENCH2"
else
    # Round 6 counted this skip as two PASSes; the asset is archived, so every
    # lane banked two assertions nothing made. A skip is a skip.
    section_skip "benchmark asset not found (archived)"
fi
echo ""

echo "[4/15] Keyword Reservation"
OUTPUT=$(./eigenscript ../tests/test_keyword_reservation.eigs 2>&1)
KEYWORD_RC=$?
check_program_status "Keyword program completed (status and final marker)" "$KEYWORD_RC" "$OUTPUT" '=== KEYWORD RESERVATION COMPLETE ==='
check "what is keyword" "$(echo "$OUTPUT" | grep -A1 '^what:' | tail -1)" "42"
check "who is keyword" "$(echo "$OUTPUT" | grep -A1 '^who:' | tail -1)" "x"
check "when is keyword" "$(echo "$OUTPUT" | grep -A1 '^when:' | tail -1)" "1" # S9-K1 (#1758): published counts are ints.

CONVERGED=$(echo "$OUTPUT" | grep 'converged=' | head -1)
echo "  INFO: Predicate values: $CONVERGED"
TOTAL=$((TOTAL + 1))
if echo "$OUTPUT" | grep -q 'converged:'; then
    echo "  PASS: converged predicate works"
    PASS=$((PASS + 1))
else
    echo "  FAIL: converged predicate"
    FAIL=$((FAIL + 1))
fi
TOTAL=$((TOTAL + 1))
if echo "$OUTPUT" | grep -q 'stable:'; then
    echo "  PASS: stable predicate works"
    PASS=$((PASS + 1))
else
    echo "  FAIL: stable predicate"
    FAIL=$((FAIL + 1))
fi
TOTAL=$((TOTAL + 1))
if echo "$OUTPUT" | grep -q 'improving:'; then
    echo "  PASS: improving predicate works"
    PASS=$((PASS + 1))
else
    echo "  FAIL: improving predicate"
    FAIL=$((FAIL + 1))
fi
TOTAL=$((TOTAL + 1))
if echo "$OUTPUT" | grep -q 'oscillating:'; then
    echo "  PASS: oscillating predicate works"
    PASS=$((PASS + 1))
else
    echo "  FAIL: oscillating predicate"
    FAIL=$((FAIL + 1))
fi
TOTAL=$((TOTAL + 1))
if echo "$OUTPUT" | grep -q 'diverging:'; then
    echo "  PASS: diverging predicate works"
    PASS=$((PASS + 1))
else
    echo "  FAIL: diverging predicate"
    FAIL=$((FAIL + 1))
fi
TOTAL=$((TOTAL + 1))
if echo "$OUTPUT" | grep -q 'equilibrium:'; then
    echo "  PASS: equilibrium predicate works"
    PASS=$((PASS + 1))
else
    echo "  FAIL: equilibrium predicate"
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[5/15] Report-Predicate Alignment"
# Golden transcript (#1298): the program's output is tests/golden/5_15.*.
golden_begin
./eigenscript ../tests/test_report_alignment.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"
RA_RC=$?
golden_add "test_report_alignment.eigs"
check_program_status "RA program exit status" "$RA_RC" "$GOLDEN_STEP_TEXT"
golden_end
echo ""

echo "[6/15] Halting: Runaway Loop Contract (#861)"
HD_OUTPUT=$(./eigenscript ../tests/test_halting_descent.eigs 2>&1)
HD_RC=$?
HD_DONE=no
if [ "$HD_RC" -eq 0 ] && rc_ok "$HD_RC" "$HD_OUTPUT" && grep -qxF '=== RUNAWAY LOOP CONTRACT COMPLETE ===' <<< "$HD_OUTPUT"; then HD_DONE=ok; fi
check "HD program completed (exit 0 and final marker)" "$HD_DONE" "ok"

# #861: the runaway loop's honest contract — the stall backstop ends it
# after ~100 quiet, non-finite or diverging iterations (was: exit at ~13 via the entropy
# defect certifying a doubling runaway as converged).
HD_ITERS=$(echo "$HD_OUTPUT" | grep -A1 'HD1:' | tail -1)
TOTAL=$((TOTAL + 1))
if [ -n "$HD_ITERS" ] && [ "$HD_ITERS" -ge 100 ] 2>/dev/null && [ "$HD_ITERS" -lt 150 ] 2>/dev/null; then
    echo "  PASS: HD1 runaway loop stalled out in $HD_ITERS iterations"
    PASS=$((PASS + 1))
else
    echo "  FAIL: HD1 loop iteration count (got '$HD_ITERS', want 100..149)"
    FAIL=$((FAIL + 1))
fi

HD_REPORT=$(echo "$HD_OUTPUT" | grep -A2 'HD1:' | tail -1)
check "HD2 final report=diverging" "$HD_REPORT" "diverging"

HD_EXIT=$(echo "$HD_OUTPUT" | grep -A3 'HD1:' | tail -1)
check "HD3 __loop_exit__=stalled" "$HD_EXIT" "stalled"

HD_DH=$(echo "$HD_OUTPUT" | grep -A4 'HD1:' | tail -1)
TOTAL=$((TOTAL + 1))
if [ -n "$HD_DH" ]; then
    echo "  PASS: HD4 final displacement reported ($HD_DH)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: HD4 final displacement empty"
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[7/15] Halting: Settled Constant (#861)"
HS_OUTPUT=$(./eigenscript ../tests/test_halting_stall.eigs 2>&1)
HS_RC=$?
check_program_status "HS program completed (status and final marker)" "$HS_RC" "$HS_OUTPUT" '=== SETTLED CONSTANT COMPLETE ==='

HS_CONV=$(echo "$HS_OUTPUT" | grep -A1 'HS1:' | tail -1)
check "HS1 converged=true at moderate H (#861: dead zone gone)" "$HS_CONV" "true"

HS_EQ=$(echo "$HS_OUTPUT" | grep -A2 'HS1:' | tail -1)
check "HS2 equilibrium=true at dH~0" "$HS_EQ" "true"

HS_H=$(echo "$HS_OUTPUT" | grep -A1 'HS2:' | tail -1)
TOTAL=$((TOTAL + 1))
if [ "$HS_H" = "42" ]; then
    echo "  PASS: HS3 current value is42 ($HS_H)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: HS3 current value differs from42"
    FAIL=$((FAIL + 1))
fi

HS_DH=$(echo "$HS_OUTPUT" | grep -A2 'HS2:' | tail -1)
check "HS4 exact integer displacement0" "$HS_DH" "0"

HS_REPORT=$(echo "$HS_OUTPUT" | grep -A3 'HS2:' | tail -1)
check "HS5 report=converged (#861)" "$HS_REPORT" "converged"
echo ""

echo "[8/15] Stable Band"
SB_OUTPUT=$(./eigenscript ../tests/test_stable_band.eigs 2>&1)
SB_RC=$?
check_program_status "SB program completed (status and final marker)" "$SB_RC" "$SB_OUTPUT" '=== STABLE BAND COMPLETE ==='

SB1_S=$(echo "$SB_OUTPUT" | grep -A1 'SB1:' | tail -1)
check "SB1 stable=false (#861: linear drift is diverging)" "$SB1_S" "false"

SB1_R=$(echo "$SB_OUTPUT" | grep -A2 'SB1:' | tail -1)
check "SB1 report=diverging (#861)" "$SB1_R" "diverging"

SB2_S=$(echo "$SB_OUTPUT" | grep -A1 'SB2:' | tail -1)
check "SB2 stable=true (#861: converged implies stable)" "$SB2_S" "true"

SB2_R=$(echo "$SB_OUTPUT" | grep -A2 'SB2:' | tail -1)
check "SB2 report=converged" "$SB2_R" "converged"
echo ""

echo "[8b] Windowed Converged"
WC_OUTPUT=$(./eigenscript ../tests/test_windowed_converged.eigs 2>&1)
WC_RC=$?
check_program_status "WC program completed (status and final marker)" "$WC_RC" "$WC_OUTPUT" '=== WINDOWED CONVERGED COMPLETE ==='
WC1=$(echo "$WC_OUTPUT" | grep -A1 'WC1:' | tail -1)
check "WC1 short trajectory cannot converge" "$WC1" "false"
WC2=$(echo "$WC_OUTPUT" | grep -A1 'WC2:' | tail -1)
check "WC2 full N quiet window converges" "$WC2" "true"
WC3=$(echo "$WC_OUTPUT" | grep -A1 'WC3:' | tail -1)
check "WC3 single transient breaks convergence" "$WC3" "false"
WC4=$(echo "$WC_OUTPUT" | grep -A2 'WC4:' | tail -1)
check "WC4 newton sqrt CERTIFIES converged (#861: dead zone gone)" "$WC4" "converged=true equilibrium=true"
WC5=$(echo "$WC_OUTPUT" | grep -A1 'WC5:' | tail -1)
# #1891: a converged one-direction tail is not equilibrium.
check "WC5 rebind-from-temp loop converges (issue #260)" "$WC5" "converged=true equilibrium=false"
echo ""

echo "[8c] Predicate Matrix"
check_eigs_suite "predicate family matrix: mutual-exclusion + co-fire edges + threshold knob + newton sqrt" \
    "test_predicate_matrix.eigs" "PREDICATE_MATRIX_ALL_PASS"
echo ""

echo "[8d] Windowed Improving"
check_eigs_suite "windowed improving: running best + relative minimum improvement + patience" \
    "test_windowed_improving.eigs" "WINDOWED_IMPROVING_ALL_PASS"
echo ""

echo "[8e] Windowed Diverging"
check_eigs_suite "windowed diverging: net-ascent + proportional vote + gray-band/sub-majority/partial-window" \
    "test_windowed_diverging.eigs" "WINDOWED_DIVERGING_ALL_PASS"
echo ""

echo "[8f] Windowed Oscillating"
check_eigs_suite "windowed oscillating: flip-count threshold + dh_zero deadband + single-reversal/partial-window" \
    "test_windowed_oscillating.eigs" "WINDOWED_OSCILLATING_ALL_PASS"
echo ""

echo "[8g] Windowed Stable"
check_eigs_suite "windowed stable: full window of small relative steps + one-percent band" \
    "test_windowed_stable.eigs" "WINDOWED_STABLE_ALL_PASS"
echo ""

echo "[8h] Windowed Equilibrium"
check_eigs_suite "windowed equilibrium: full-window zero-mean low-variance + mean/variance gates + partial-window" \
    "test_windowed_equilibrium.eigs" "WINDOWED_EQUILIBRIUM_ALL_PASS"
check_eigs_suite "named observer predicates: <pred> of x binds the named slot, not the last-observed alias" \
    "test_named_predicates.eigs" "All tests passed"
echo ""

echo "[9/15] Assert"
check_binary_fingerprint
AS_OUTPUT=$(./eigenscript ../tests/test_assert.eigs 2>&1)
AS_RC=$?
check_program_status "Assert program completed (status and final marker)" "$AS_RC" "$AS_OUTPUT" '=== ASSERT COMPLETE ==='
check "AS1 assert true passes" "$(echo "$AS_OUTPUT" | grep 'pass1')" "pass1"
check "AS2 assert list passes" "$(echo "$AS_OUTPUT" | grep 'pass2')" "pass2"

TOTAL=$((TOTAL + 1))
AS3_OUT=$(./eigenscript ../tests/test_assert_fail.eigs </dev/null 2>&1); AS3_RC=$?
if rc_expect 1 "$AS3_RC" "$AS3_OUT"; then
    echo "  PASS: AS3 assert false exits non-zero"
    PASS=$((PASS + 1))
else
    echo "  FAIL: AS3 assert false should exit 1 with no sanitizer report (rc=$AS3_RC)"
    printf '%s\n' "$AS3_OUT" | eigs_failure_output
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[10/15] Observe Snapshot"
OB_OUTPUT=$(./eigenscript ../tests/test_observe.eigs 2>&1)
OB_RC=$?
check_program_status "Observe program completed (status and final marker)" "$OB_RC" "$OB_OUTPUT" '=== OBSERVE COMPLETE ==='

OB1_TYPE=$(echo "$OB_OUTPUT" | grep -A1 'OB1:' | tail -1)
check "OB1 observe type=list" "$OB1_TYPE" "list"

OB1_RPT=$(echo "$OB_OUTPUT" | grep -A2 'OB1:' | tail -1)
TOTAL=$((TOTAL + 1))
if [ -n "$OB1_RPT" ]; then
    echo "  PASS: OB1 observe report present ($OB1_RPT)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: OB1 observe report empty"
    FAIL=$((FAIL + 1))
fi

OB2_R=$(echo "$OB_OUTPUT" | grep -A1 'OB2:' | tail -1)
TOTAL=$((TOTAL + 1))
if [ -n "$OB2_R" ]; then
    echo "  PASS: OB2 report matches ($OB2_R)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: OB2 report empty"
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[11/15] Loop Exit Reason"
LE_OUTPUT=$(./eigenscript ../tests/test_loop_exit.eigs 2>&1)
LE_RC=$?
LE_DONE=no
if [ "$LE_RC" -eq 0 ] && rc_ok "$LE_RC" "$LE_OUTPUT" && grep -qxF '=== LOOP EXIT COMPLETE ===' <<< "$LE_OUTPUT"; then LE_DONE=ok; fi
check "LE program completed (exit 0 and final marker)" "$LE_DONE" "ok"

LE1_EXIT=$(echo "$LE_OUTPUT" | grep -A1 'LE1:' | tail -1)
check "LE1 runaway exit=stalled (#861: false-converged exit gone)" "$LE1_EXIT" "stalled"

LE1_ITERS=$(echo "$LE_OUTPUT" | grep -A2 'LE1:' | tail -1)
TOTAL=$((TOTAL + 1))
# N6 prints this whole observer count with .0; retain the positive-count check.
LE1_ITERS_WHOLE=${LE1_ITERS%.0}
if [ -n "$LE1_ITERS" ] && [ "$LE1_ITERS_WHOLE" -gt 0 ] 2>/dev/null; then
    echo "  PASS: LE1 iterations=$LE1_ITERS"
    PASS=$((PASS + 1))
else
    echo "  FAIL: LE1 iterations (got '$LE1_ITERS')"
    FAIL=$((FAIL + 1))
fi

LE2_EXIT=$(echo "$LE_OUTPUT" | grep -A1 'LE2:' | tail -1)
check "LE2 constant exit=normal (#861: converged fires, no stall needed)" "$LE2_EXIT" "normal"
echo ""

echo "[Structural Equality] test_equality.eigs"
EQ_OUTPUT=$(./eigenscript ../tests/test_equality.eigs 2>&1)
EQ_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$EQ_RC" "$EQ_OUTPUT" && echo "$EQ_OUTPUT" | grep -qxF "All tests passed"; then
    echo "  PASS: all structural-equality checks"; PASS=$((PASS + 1))
else
    echo "  FAIL: structural-equality"; FAIL=$((FAIL + 1))
    echo "$EQ_OUTPUT" | grep -iE "ASSERT|error" | head -5
fi
echo ""

echo "[Number Formatting] test_number_format.eigs"
NF_OUTPUT=$(./eigenscript ../tests/test_number_format.eigs 2>&1)
NF_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$NF_RC" "$NF_OUTPUT" && echo "$NF_OUTPUT" | grep -qxF "All tests passed"; then
    echo "  PASS: all number-format round-trip checks"; PASS=$((PASS + 1))
else
    echo "  FAIL: number-format"; FAIL=$((FAIL + 1))
    echo "$NF_OUTPUT" | grep -iE "ASSERT|error" | head -5
fi
echo ""

echo "[Security Hardening] test_security_hardening.eigs"
SH_OUTPUT=$(./eigenscript ../tests/test_security_hardening.eigs 2>&1)
SH_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$SH_RC" "$SH_OUTPUT" && echo "$SH_OUTPUT" | grep -qxF "All tests passed"; then
    echo "  PASS: secure_equals + parser depth guard"; PASS=$((PASS + 1))
else
    echo "  FAIL: security-hardening (possible crash/regression)"; FAIL=$((FAIL + 1))
    echo "$SH_OUTPUT" | grep -iE "ASSERT" | head -5
fi
echo ""

echo "[JSON Depth / DoS guard] test_json_depth.eigs"
JD_OUTPUT=$(./eigenscript ../tests/test_json_depth.eigs 2>&1)
JD_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$JD_RC" "$JD_OUTPUT" && echo "$JD_OUTPUT" | grep -qxF "All tests passed"; then
    echo "  PASS: deep-JSON guard (decode + encode) + nested parsing"; PASS=$((PASS + 1))
else
    echo "  FAIL: json-depth (possible crash/regression)"; FAIL=$((FAIL + 1))
    echo "$JD_OUTPUT" | grep -iE "ASSERT|error" | head -5
fi
echo ""

echo "[Call Semantics] test_call_semantics.eigs"
check_eigs_suite "all call-semantics/aliasing checks" test_call_semantics.eigs "All tests passed"
echo ""

echo "[STEM Accuracy] test_stem_accuracy.eigs"
SA_OUTPUT=$($EIGS_TMO ./eigenscript ../tests/test_stem_accuracy.eigs </dev/null 2>&1)
SA_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$SA_RC" "$SA_OUTPUT" && echo "$SA_OUTPUT" | grep -qxF "All STEM accuracy checks passed"; then
    echo "  PASS: all STEM known-answer checks"; PASS=$((PASS + 1))
else
    echo "  FAIL: STEM accuracy"; FAIL=$((FAIL + 1))
    echo "$SA_OUTPUT" | grep -iE "FAIL|error" | head -10
fi
echo ""

echo "[Coercion] test_coercion.eigs"
CO_OUTPUT=$(./eigenscript ../tests/test_coercion.eigs 2>&1)
CO_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$CO_RC" "$CO_OUTPUT" && echo "$CO_OUTPUT" | grep -qxF "All tests passed"; then
    echo "  PASS: all coercion checks"; PASS=$((PASS + 1))
else
    echo "  FAIL: coercion"; FAIL=$((FAIL + 1))
    echo "$CO_OUTPUT" | grep -iE "ASSERT|error" | head -5
fi
echo ""

echo "[12/15] Type Labels"
TY_OUTPUT=$(./eigenscript ../tests/test_type.eigs 2>&1)
TY_RC=$?
check_program_status "Type program completed (status and final marker)" "$TY_RC" "$TY_OUTPUT" '=== TYPE COMPLETE ==='

TY_NUM=$(echo "$TY_OUTPUT" | grep -A1 'TY1:' | tail -1)
check "TY1 type of num" "$TY_NUM" "num"

TY_STR=$(echo "$TY_OUTPUT" | grep -A2 'TY1:' | tail -1)
check "TY2 type of str" "$TY_STR" "str"

TY_LIST=$(echo "$TY_OUTPUT" | grep -A3 'TY1:' | tail -1)
check "TY3 type of list" "$TY_LIST" "list"

TY_BUILTIN=$(echo "$TY_OUTPUT" | grep -A4 'TY1:' | tail -1)
check "TY4 type of builtin" "$TY_BUILTIN" "builtin"
echo ""

echo "[13/15] JSON Round-Trip"
JS_OUTPUT=$(./eigenscript ../tests/test_json.eigs 2>&1)
JS_RC=$?
check_program_status "JSON program completed (status and final marker)" "$JS_RC" "$JS_OUTPUT" '=== JSON COMPLETE ==='

JS1_NUM=$(echo "$JS_OUTPUT" | grep -A1 'JS1:' | tail -1)
check "JS1 encode number" "$JS1_NUM" "42"

JS1_STR=$(echo "$JS_OUTPUT" | grep -A2 'JS1:' | tail -1)
check "JS2 encode string" "$JS1_STR" "\"hello\""

JS2_LIST=$(echo "$JS_OUTPUT" | grep -A1 'JS2:' | tail -1)
check "JS3 encode list" "$JS2_LIST" "[1,2,3]"

JS3_RT=$(echo "$JS_OUTPUT" | grep -A1 'JS3:' | tail -1)
check "JS4 round-trip" "$JS3_RT" "[1,2,3]"

JS4_KEY=$(echo "$JS_OUTPUT" | grep -A1 'JS4:' | tail -1)
check "JS5 object decode key" "$JS4_KEY" "eigen"

JS5_HAS=$(echo "$JS_OUTPUT" | grep 'JS5 presence checks passed')
check "JS6 json_has presence semantics (#1652)" "$JS5_HAS" "JS5 presence checks passed"
echo ""

check_eigs_suite "reduction builtins dot/sum/norm (vs explicit loop + edge cases)" \
    "test_dot.eigs" "DOT_OK"
echo ""

echo "[15/15] try_parse Validation"
# Golden transcript (#1298): the program's output is tests/golden/15_15.*.
golden_begin
./eigenscript ../tests/test_try_parse.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"
TP_RC=$?
golden_add "test_try_parse.eigs"
check_program_status "try_parse program exit status" "$TP_RC" "$GOLDEN_STEP_TEXT"
golden_end
echo ""

echo "[16/16] Error Messages"
check_binary_fingerprint

# The three direct-run helpers below decide on the program's exit code AND
# its sanitizer output through rc_expect (#2306). Each used to look at one
# thing only: check_exit sent all output to /dev/null, check_stderr ran
# `./eigenscript ... || true`, and check_stdout dropped stderr. A sanitizer
# report on the error path then passed, because ASan's halt exit code is the
# language's error exit code, 1.
# check_stderr NAME SCRIPT SUBSTR [WANT_RC=1] — every row is an error program.
check_stderr() {
    TOTAL=$((TOTAL + 1))
    local test_name="$1"
    local script="$2"
    local expected_substr="$3"
    local cs_want="${4:-1}"
    local tmpfile
    tmpfile=$(mktemp /tmp/eigs_test_XXXXXX.eigs)
    printf '%s\n' "$script" > "$tmpfile"
    local errfile cs_rc
    errfile=$(mktemp /tmp/eigs_err_XXXXXX.txt)
    ./eigenscript "$tmpfile" >"$errfile" 2>&1; cs_rc=$?
    if rc_expect "$cs_want" "$cs_rc" "$(cat "$errfile")" && grep -q "$expected_substr" "$errfile"; then
        echo "  PASS: $test_name"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: $test_name (rc=$cs_rc, want $cs_want and no sanitizer report; output: '$(cat "$errfile")', expected to contain '$expected_substr')"
        FAIL=$((FAIL + 1))
    fi
    rm -f "$tmpfile" "$errfile"
}

check_exit() {
    TOTAL=$((TOTAL + 1))
    local test_name="$1"
    local script="$2"
    local expected_exit="$3"
    local tmpfile ce_out
    tmpfile=$(mktemp /tmp/eigs_test_XXXXXX.eigs)
    printf '%s\n' "$script" > "$tmpfile"
    local actual_exit=0
    ce_out=$(./eigenscript "$tmpfile" 2>&1) || actual_exit=$?
    rm -f "$tmpfile"
    if rc_expect "$expected_exit" "$actual_exit" "$ce_out"; then
        echo "  PASS: $test_name"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: $test_name (exit $actual_exit, expected $expected_exit and no sanitizer report)"
        printf '%s\n' "$ce_out" | eigs_failure_output
        FAIL=$((FAIL + 1))
    fi
}

check_exit "EM1 parse error aborts with exit 1" 'x is @' "1"
check_stderr "EM2 parse error names the token" 'if x > 0
    print of x' "expected ':'"
check_stderr "EM3 unknown char shows character" 'x is @' "unexpected character"
# #407 increment 2: column-carrying parse errors print an excerpt + caret.
check_stderr "EM24 parse error prints source excerpt" 'if x > 0
    print of x' "1 | if x > 0"
check_stderr "EM25 caret lands on the error column" 'x is 2 x is 3' "|        \^"
# #407 residual: uncaught RUNTIME errors print the same excerpt + caret,
# with the column attributed to the failing token (the '[' of the failing
# subscript here) via the per-byte cols[] table + deferred CHECK_ERROR print.
check_stderr "EM26 runtime error prints source excerpt" 'items is [1,2,3]
print of items[10]' "2 | print of items\[10\]"
check_stderr "EM27 runtime caret lands on the failing column" 'items is [1,2,3]
print of items[10]' "|               \^"
check_stderr "EM4 type error on bad subtraction" 'x is [1,2] - 5' "Error .*:1: cannot apply"
check_stderr "EM5 index out of bounds" 'items is [1,2,3]
print of items[10]' "Error .*:2: index 10 out of range"
EIGS_STRICT=1 check_stderr "EM6 strict division by zero raises" 'print of (10 / 0)' "Error .*:1: arithmetic: non-finite arithmetic result (infinity)"
check_stderr "EM7 undefined variable includes line" 'x is 1
y is 2
print of z' "Error .*:3: undefined variable"
check_stderr "EM8 calling non-function" 'x is 5
y is x of 10' "Error .*:2: cannot call num"
check_stderr "EM9 cannot index num" 'x is 42
print of x[0]' "Error .*:2: cannot index num"
check_stderr "EM10 nested if line accuracy" 'x is 1
if x == 1:
    y is 2
    if y == 2:
        z is y[0]' "Error .*:5: cannot index num"
check_stderr "EM11 function body line" 'define foo as:
    return n - "bad"
result is foo of 5' "Error .*:2: cannot apply"
check_stderr "EM12 loop body line" 'items is [1, 2, 3]
for i in items:
    x is i * 2
    print of missing' "Error .*:4: undefined variable"
check_stderr "EM13 elif branch line" 'x is 5
if x == 1:
    print of "one"
elif x == 5:
    y is x[0]' "Error .*:5: cannot index"
# An *uncaught* runtime error must fail loudly: non-zero exit, and no further
# statements run. Strict float division by zero is such an error (see EM15).
check_exit "EM14 uncaught runtime error exits non-zero" 'x is [1] - 5' "1"
EIGS_STRICT=1 check_exit "EM15 strict division by zero exits non-zero" 'x is 10 / 0' "1"

# Regression: uncaught error halts execution (statement after must not run)
EM16_SRC=$(mktemp /tmp/eigs_em16_XXXXXX.eigs); EM16_ERR=$(mktemp /tmp/eigs_em16_err_XXXXXX.txt)
printf '%s\n' 'x is undefined_thing' 'print of "AFTER"' > "$EM16_SRC"
EM16_OUT=$(./eigenscript "$EM16_SRC" 2>"$EM16_ERR"); EM16_RC=$?
EM16_ERRTXT=$(cat "$EM16_ERR"); rm -f "$EM16_SRC" "$EM16_ERR"
TOTAL=$((TOTAL + 1))
if [ -z "$EM16_OUT" ] && rc_expect 1 "$EM16_RC" "$EM16_ERRTXT"; then
    echo "  PASS: EM16 uncaught error halts (no output after)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: EM16 statement ran after uncaught error, or rc/sanitizer (rc=$EM16_RC, want 1; got '$EM16_OUT')"
    printf '%s\n' "$EM16_ERRTXT" | eigs_failure_output
    FAIL=$((FAIL + 1))
fi

# Regression: stack overflow exits non-zero (single error, not a cascade)
check_exit "EM17 stack overflow exits non-zero" 'define r(n) as:
    return 1 + (r of (n + 1))
print of (r of 0)' "1"

# #157: destructure pattern parser UX — specific errors instead of falling
# through to generic list-literal expression errors.
check_stderr "EM21 destructure trailing comma" '[a, b,] is [1, 2]' \
    "trailing comma in destructuring pattern"
check_stderr "EM22 destructure non-ident target" '[a[0], b] is [1, 2]' \
    "destructuring pattern requires identifiers"
EM23_SCRIPT=$(printf '['; for i in $(seq 0 69); do [ $i -gt 0 ] && printf ', '; printf 'n%d' $i; done; printf '] is [0]')
check_stderr "EM23 destructure exceeds 64 names" "$EM23_SCRIPT" \
    "destructuring pattern exceeds 64 names"

# Regression: a caught error still allows the program to succeed (exit 0)
check_exit "EM18 caught error exits 0" 'try:
    x is undefined_thing
catch e:
    print of "ok"' "0"

# #406: catch binds {kind, message, line} for built-in runtime errors.
# check() compares stdout exactly; these run the program and grep stdout.
# check_stdout NAME SCRIPT SUBSTR [WANT_RC=0] — stdout is matched; stderr is
# kept apart (so it cannot satisfy the match) and classified (#2306).
check_stdout() {
    TOTAL=$((TOTAL + 1))
    local test_name="$1"
    local script="$2"
    local expected_substr="$3"
    local cs_want="${4:-0}"
    local tmpfile
    tmpfile=$(mktemp /tmp/eigs_test_XXXXXX.eigs)
    printf '%s\n' "$script" > "$tmpfile"
    local outfile errfile cs_rc
    outfile=$(mktemp /tmp/eigs_out_XXXXXX.txt)
    errfile=$(mktemp /tmp/eigs_err_XXXXXX.txt)
    ./eigenscript "$tmpfile" >"$outfile" 2>"$errfile"; cs_rc=$?
    if rc_expect "$cs_want" "$cs_rc" "$(cat "$errfile")" && grep -qF "$expected_substr" "$outfile"; then
        echo "  PASS: $test_name"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: $test_name (rc=$cs_rc, want $cs_want and no sanitizer report; output: '$(cat "$outfile")', expected to contain '$expected_substr')"
        eigs_failure_output < "$errfile"
        FAIL=$((FAIL + 1))
    fi
    rm -f "$tmpfile" "$outfile" "$errfile"
}

check_stdout "EM26 catch binds kind from the closed set" 'try:
    x is undefined_thing
catch e:
    print of e.kind' "undefined_name"
check_stdout "EM27 catch message carries no Error-line frame" 'try:
    v is [1,2][9]
catch e:
    print of e.message' "index 9 out of range (list length 2)"
check_stdout "EM28 catch line is the failing source line" 'x is 1
try:
    y is [1] - 1
catch e:
    print of e.line' "3"
check_stdout "EM29 thrown string binds untouched (no dict wrap)" 'try:
    throw of "boom"
catch e:
    print of (type of e)' "str"
check_stdout "EM30 assert failure is catchable with kind assert" 'try:
    assert of [1 == 2, "nope"]
catch e:
    print of e.kind' "assert"
echo ""

# [18] File I/O builtins: read_text, write_text, exec_capture
echo "[18/18] File I/O Builtins"
check_binary_fingerprint
# #1361 EIGS_STRICT=0: pins the wrong-type stand-ins read_text(42)="", write_text(bad)=0, exec_capture(bad)=[-1,""] (RT3/WT3/EC3/EC4).
FIO_OUTPUT=$(suite_program_run test_file_io.eigs ./eigenscript ../tests/test_file_io.eigs 2>&1)
FIO_RC=$?

if rc_ok "$FIO_RC" "$FIO_OUTPUT" && echo "$FIO_OUTPUT" | grep -qxF "All file_io tests passed"; then
    # All asserts passed — count individual checks
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: RT1 read existing file"
    echo "  PASS: RT2 read missing file"
    echo "  PASS: RT3 read bad arg"
    echo "  PASS: WT1 write and read back"
    echo "  PASS: WT2 write empty"
    echo "  PASS: WT3 bad args"
    echo "  PASS: EC1 basic command"
    echo "  PASS: EC2 failing command"
    echo "  PASS: EC3 bad arg return"
    echo "  PASS: EC4 non-string arg"
    echo "  PASS: EC5 cat stdin /dev/null"
    echo "  PASS: EC6 timeout form completes"
    echo "  PASS: EC7 timeout fires"
    echo "  PASS: EC7 timeout returns -2"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: file_io tests (assert failed)"
    echo "$FIO_OUTPUT" | grep -i "assert\|error" | head -5
fi
# Clean up temp files
rm -f /tmp/eigen_test_wt1.txt /tmp/eigen_test_wt2.txt
echo ""

# [19] String and math builtins
echo "[19/19] String & Math Builtins"
check_binary_fingerprint
SM_OUTPUT=$(./eigenscript ../tests/test_string_math.eigs 2>&1)
SM_RC=$?

if rc_ok "$SM_RC" "$SM_OUTPUT" && echo "$SM_OUTPUT" | grep -qxF "All string_math tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all string/math checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: string_math tests (assert failed)"
    echo "$SM_OUTPUT" | grep -i "assert\|error" | head -5
fi
echo ""

# [20] System builtins (random, args, paths, filesystem)
echo "[20/21] System Builtins"
check_binary_fingerprint
SYS_OUTPUT=$(./eigenscript ../tests/test_system.eigs 2>&1); SYS_RC=$?

if rc_ok "$SYS_RC" "$SYS_OUTPUT" && echo "$SYS_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all system checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: system tests (assert failed)"
    echo "$SYS_OUTPUT" | grep -i "assert\|error" | head -5
fi
echo ""

# [22] F-string interpolation
echo "[22/27] F-String Interpolation"
check_binary_fingerprint
FS_OUTPUT=$(./eigenscript ../tests/test_fstrings.eigs 2>&1); FS_OUTPUT_RC=$?
FS_OUTPUT_N=$(derive_count "$FS_OUTPUT" "[22/27] F-Strings")
if rc_ok "$FS_OUTPUT_RC" "$FS_OUTPUT" && echo "$FS_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + FS_OUTPUT_N))
    PASS=$((PASS + FS_OUTPUT_N))
    echo "  PASS: all $FS_OUTPUT_N f-string checks"
else
    TOTAL=$((TOTAL + FS_OUTPUT_N))
    FAIL=$((FAIL + FS_OUTPUT_N))
    echo "  FAIL: f-string tests"
    echo "$FS_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [105] Over-long identifiers (#305). Names longer than the old 256-byte fixed
# lexer buffer must lex as a single token (strbuf-grown), not be silently
# truncated and split — a split surfaces as an undefined-variable/parse error.
echo "[105] Over-Long Identifiers (#305)"
check_eigs_suite "260/256/500-char identifiers round-trip" test_long_identifier.eigs "All tests passed"

# [106] Local pure-value cycles (#307). Self-/mutually-referential lists & dicts
# built in a local scope and dropped — reclaimed only by the Bacon-Rajan
# possible-root hook (gc_note_possible_root); before it they leaked unbounded.
# STRICT exit gate (no rc_ok leak tolerance), the value-cycle analogue of [87]:
# a LeakSanitizer exit here is a collector regression, not a tolerated leak.
echo "[106] Local Value Cycles (#307)"
TOTAL=$((TOTAL + 1))
VC_OUTPUT=$(./eigenscript ../tests/test_value_cycles.eigs </dev/null 2>&1); VC_OUTPUT_RC=$?
if [ "$VC_OUTPUT_RC" = "0" ] && echo "$VC_OUTPUT" | grep -q "All tests passed"; then
    PASS=$((PASS + 1))
    echo "  PASS: value cycles reclaimed; live cycle survives (leak-clean)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: value-cycle checks (rc=$VC_OUTPUT_RC — must be leak-clean)"
    echo "$VC_OUTPUT" | grep -iE "FAIL|LeakSanitizer|assert|error" | head -5
fi

# #1442: the possible-root buffer must re-arm from survivors. The measured
# issue shape makes about 1036 collections under v0.42.0, but only 133 under
# the walked-universe rule. Count collections, never elapsed time; the wide
# band allows unrelated GC changes while refusing that ~8x collapse. This row
# checks the hot-list cadence; the AOT compile measurement checks #1096's
# separate large-live-graph cost-aware behavior.
TOTAL=$((TOTAL + 1))
GCT_OUTPUT=$($EIGS_TMO env EIGS_GC_DEBUG=1 ./eigenscript ../tests/test_gc_trigger.eigs </dev/null 2>&1); GCT_RC=$?
GCT_COUNT=$(awk '/^\[gc\] universe [0-9][0-9]*, freed [0-9][0-9]*, live captured [0-9][0-9]*$/ {n++} END {print n+0}' <<< "$GCT_OUTPUT")
GCT_GC_LINES=$(awk '/^\[gc\]/ {n++} END {print n+0}' <<< "$GCT_OUTPUT")
lsan_classify "$GCT_OUTPUT"; GCT_CLASS=$?
if [ "$GCT_RC" = "0" ] && [ "$GCT_CLASS" = "2" ] &&
   [ "$GCT_GC_LINES" = "$GCT_COUNT" ] &&
   [ "$GCT_COUNT" -ge 700 ] && [ "$GCT_COUNT" -le 1500 ] &&
   grep -Fxq '5000' <<< "$GCT_OUTPUT" && grep -Fxq 'GC_TRIGGER_OK' <<< "$GCT_OUTPUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: hot-list possible-root cadence ($GCT_COUNT collections)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: possible-root cadence ($GCT_COUNT/$GCT_GC_LINES collection/debug lines, rc=$GCT_RC, sanitizer=$GCT_CLASS; expected 700..1500 and clean exit)"
    printf '%s\n' "$GCT_OUTPUT" | tail -8
fi

# #1442 round 2: 4,000 retained cyclic rows with 32 references each, then
# 100,000 short-lived task records. A node-only survivor budget rescans the
# dense graph 30 times (base: 11). Allow at most 18 collections so this real
# regression goes red; require debug coverage, correct output and clean exit.
# Together with the hot-list row this bounds both sides of the cadence.
TOTAL=$((TOTAL + 1))
GCD_OUTPUT=$($EIGS_TMO env EIGS_GC_DEBUG=1 ./eigenscript ../tests/test_gc_dense_trigger.eigs </dev/null 2>&1); GCD_RC=$?
GCD_COUNT=$(awk '/^\[gc\] universe [0-9][0-9]*, freed [0-9][0-9]*, live captured [0-9][0-9]*$/ {n++} END {print n+0}' <<< "$GCD_OUTPUT")
GCD_GC_LINES=$(awk '/^\[gc\]/ {n++} END {print n+0}' <<< "$GCD_OUTPUT")
lsan_classify "$GCD_OUTPUT"; GCD_CLASS=$?
if [ "$GCD_RC" = "0" ] && [ "$GCD_CLASS" = "2" ] &&
   [ "$GCD_GC_LINES" = "$GCD_COUNT" ] &&
   [ "$GCD_COUNT" -ge 2 ] && [ "$GCD_COUNT" -le 18 ] &&
   grep -Fxq '4001' <<< "$GCD_OUTPUT" && grep -Fxq 'GC_DENSE_OK' <<< "$GCD_OUTPUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: dense-survivor possible-root cadence ($GCD_COUNT collections)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: dense-survivor cadence ($GCD_COUNT/$GCD_GC_LINES collection/debug lines, rc=$GCD_RC, sanitizer=$GCD_CLASS; expected 2..18 and clean exit)"
    printf '%s\n' "$GCD_OUTPUT" | tail -8
fi

# [107] Meta-interpreter parity (#306). lib/eigen.eigs (the meta-circular
# interpreter) must agree with the C evaluator on and/or value-returning
# short-circuit, raising on unbound identifiers, and div/mod-by-zero values —
# the divergences it used to ship while claiming "full parity". Since #1111 it
# also pins the #1102 reservation: report/report_value cannot be bound and
# need an identifier operand — native E005 and meta both raise. Since #1057 it
# also pins module namespaces on both evaluators (read, write, `_`-privacy,
# rebinding) and that `import` resolves from any working directory — the file
# is run from src/ here and from the repo root by hand, and must be green from
# both.
echo "[107] Meta-Interpreter Parity (#306, #1111, #1057)"
check_eigs_suite "eigen_run matches C VM (and/or operands, unbound raises, div/0, report/report_value reservation #1111, module namespaces + import resolution #1057)" test_meta_parity.eigs "All tests passed"
check_eigs_suite "eigen_run f-strings ignore a host rebinding of str (#1322)" test_meta_fstr_host_str.eigs "All tests passed"
check_eigs_suite "eigen_run string escapes match the C VM (#1878)" test_meta_string_escapes.eigs "All tests passed"

# [108] sandbox_run allocation budget (#292). The size-controlled allocators
# (zeros/fill/buffer/range) charge a per-run byte budget so untrusted generated
# code can't exhaust memory (single big alloc or aggregate) into an uncatchable
# x_oom/abort(); exceeding it returns {ok:0}. Includes the cumulative (F2) case.
echo "[108] Sandbox Allocation Budget (#292)"
check_eigs_suite "budget rejects bombs ({ok:0}), allows small, cumulative, per-run reset" test_sandbox_budget.eigs "All tests passed"

# [109] throw propagation across call frames (#322). A throw out of a called
# function must unwind to the nearest enclosing try — NOT keep running the
# caller's remaining statements. Covers multi-level, loop-in-fn, inner-catch
# (no over-unwind), and a JIT-hot throwing chain.
echo "[109] Throw Unwind Across Frames (#322)"
check_eigs_suite "nested throw halts caller's later statements; unwinds to enclosing try" test_throw_unwind.eigs "All tests passed"

# [110] compiler loop-context caps (#335/#336). Break #65+ in one loop used to
# emit the env cleanup without its jump (double free); loops nested past 32
# used to bind break to the 32nd loop's context (wrong target + stack
# corruption). Both caps are now dynamic.
echo "[110] Loop Caps: 65+ breaks, 33-deep nesting (#335/#336)"
check_eigs_suite "65th break in for/while; break in 33rd nested loop" test_loop_caps.eigs "All tests passed"

# [111] parser statement cap (#327). Statements past a fixed 4096 cap were
# parsed then silently dropped — at program level and inside blocks (a big
# define lost its return). Both statement arrays now grow on demand.
echo "[111] Statement Cap: 4200-stmt program + block (#327)"
check_eigs_suite "no silent truncation past 4096 statements" test_stmt_cap.eigs "All tests passed"

# [112] stray break/continue (#337). Outside any loop they are compile
# errors (were silent no-ops); compile-stage diagnostics fail eval /
# load_file / import with a catchable error instead of running a
# placeholder chunk. Direct-source rc=1 covered by examples/errors/ [90].
echo "[112] Stray break/continue Are Compile Errors (#337)"
check_eigs_suite "eval'd stray break/continue raise; in-loop still works" test_stray_break.eigs "All tests passed"

# [113] statement terminator (#326). Leftover tokens after a complete
# statement are a parse error (were a silent second statement on the same
# line — the `throw "x"` typo class). Meta-interpreter enforces the same.
# Direct-source rc=1 covered by examples/errors/ [90].
echo "[113] Statement Terminator Enforced (#326)"
check_eigs_suite "one statement per line; eval/meta parity" test_stmt_terminator.eigs "All tests passed"

# [114] compile scaling guards (#341). Constant indices are u16 operands:
# a pool past 65536 entries is a clean compile error (it used to WRAP and
# crash in env_hash_name on a NULL intern). Generated at test time (a
# 34k-statement file is not worth committing).
echo "[114] Constant-Pool u16 Ceiling (#341)"
CPG_FILE=$(mktemp /tmp/eigs_cpool_XXXX.eigs)
python3 -c "
n = 34000
print('\n'.join(f'w{i} is {i}' for i in range(n)))
print('print of \"should-not-run\"')" > "$CPG_FILE"
CPG_OUTPUT=$(./eigenscript "$CPG_FILE" </dev/null 2>&1); CPG_RC=$?
CPG_MSGS=$(echo "$CPG_OUTPUT" | grep -c "constant pool exceeds 65536" || true)
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$CPG_RC" "$CPG_OUTPUT" && [ "$CPG_MSGS" = "1" ] \
   && ! echo "$CPG_OUTPUT" | grep -q "should-not-run"; then
    PASS=$((PASS + 1))
    echo "  PASS: >65536-constant chunk fails cleanly (one diagnostic, no run)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: constant-pool ceiling (rc=$CPG_RC msgs=$CPG_MSGS)"
    echo "$CPG_OUTPUT" | head -3
fi
rm -f "$CPG_FILE"

# [114b] Compile-depth guard reports (#912). The guard at compiler.c's
# compile_node was the one g_parse_errors++ site in the file that printed
# nothing, so a program that tripped it died with a bare "N compile error(s)
# — aborting" and --lint stayed clean. It bites through f-strings above all:
# the lexer desugars one into a `+` chain (~2 levels per interpolation), so a
# long status line reaches the limit with nothing nested-looking in the
# source. Asserts the diagnostic exists, names a line, appears exactly ONCE
# (the guard trips again at every sibling), and that the threshold itself has
# not moved — 62 interpolations must still compile and run.
echo "[114b] Compile-depth guard diagnostic (#912)"
CDG_DEEP=$(mktemp /tmp/eigs_depth_XXXX.eigs)
CDG_OK=$(mktemp /tmp/eigs_depth_ok_XXXX.eigs)
CDG_TWO=$(mktemp /tmp/eigs_depth_two_XXXX.eigs)
python3 -c "
parts = ''.join('a%d={x}' % i for i in range(63))
print('x is 1')
print('print of f\"%s\"' % parts)
print('print of \"should-not-run\"')" > "$CDG_DEEP"
python3 -c "
parts = ''.join('a%d={x}' % i for i in range(62))
print('x is 1')
print('print of f\"%s\"' % parts)" > "$CDG_OK"
python3 -c "
parts = ''.join('a%d={x}' % i for i in range(70))
print('x is 1')
print('print of f\"%s\"' % parts)
print('print of f\"%s\"' % parts)" > "$CDG_TWO"

CDG_OUT=$(./eigenscript "$CDG_DEEP" </dev/null 2>&1); CDG_RC=$?
CDG_MSGS=$(echo "$CDG_OUT" | grep -c "expression nesting too deep" || true)
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$CDG_RC" "$CDG_OUT" && [ "$CDG_MSGS" = "1" ] \
   && echo "$CDG_OUT" | grep -q "Compile error line 2:" \
   && ! echo "$CDG_OUT" | grep -q "should-not-run"; then
    PASS=$((PASS + 1))
    echo "  PASS: too-deep expression names its line (was: silent, count only)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: compile-depth diagnostic (rc=$CDG_RC msgs=$CDG_MSGS)"
    echo "$CDG_OUT" | head -3
fi

CDG_OK_OUT=$(./eigenscript "$CDG_OK" </dev/null 2>&1); CDG_OK_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 0 "$CDG_OK_RC" "$CDG_OK_OUT" && echo "$CDG_OK_OUT" | grep -q "a61=1"; then
    PASS=$((PASS + 1))
    echo "  PASS: an f-string just under the limit still compiles and runs"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: under-limit f-string regressed (rc=$CDG_OK_RC)"
    echo "$CDG_OK_OUT" | head -3
fi

CDG_TWO_OUT=$(./eigenscript "$CDG_TWO" </dev/null 2>&1); CDG_TWO_RC=$?
CDG_TWO_MSGS=$(echo "$CDG_TWO_OUT" | grep -c "expression nesting too deep" || true)
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$CDG_TWO_RC" "$CDG_TWO_OUT" && [ "$CDG_TWO_MSGS" = "1" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: two too-deep expressions still report once per compile"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: depth diagnostic not deduped, or rc/sanitizer (rc=$CDG_TWO_RC msgs=$CDG_TWO_MSGS)"
fi
rm -f "$CDG_DEEP" "$CDG_OK" "$CDG_TWO"

# [120] OP_LINE 32-bit operand (#630). The line operand was u16, so every
# line past 65535 wrapped (line % 65536) and two assignments exactly 65536
# lines apart collapsed onto one stamp — 'what is x at L' then returned the
# wrong value at rc=0, and errors/traces past 65535 misreported the line.
# Generated at test time (a 70k-line file is not worth committing). Two
# assignments 65536 apart: x=111 at line A, x=222 at line A+65536. Both
# tiers must agree, so the JIT tier runs with thresholds forced low.
echo "[120] OP_LINE 32-bit line operand (#630)"
LW_FILE=$(mktemp /tmp/eigs_linewrap_XXXX.eigs)
python3 -c "
A = 4464
B = A + 65536
L = ['pad is 1'] * B
L[0] = 'x is 0'; L[A-1] = 'x is 111'; L[B-1] = 'x is 222'
body = ['r1 is what is x at %d' % A, 'print of r1',
        'r2 is what is x at %d' % B, 'print of r2',
        'boom is undefined_xyz_at_%d' % B]
print('\n'.join(L + body))" > "$LW_FILE"
TOTAL=$((TOTAL + 1))
LW_OK=1
# Interpreter tier
LW_INT=$(EIGS_JIT_OFF=1 ./eigenscript "$LW_FILE" </dev/null 2>&1); LW_INT_RC=$?
# JIT tier (thresholds forced low so any hot region compiles)
LW_JIT=$(EIGS_JIT_ENTRY_THRESHOLD=1 EIGS_JIT_ITER_THRESHOLD=10 EIGS_JIT_OSR_THRESHOLD=50 \
         ./eigenscript "$LW_FILE" </dev/null 2>&1); LW_JIT_RC=$?
# Both tiers end on the uncaught `boom` error: exit 1, no sanitizer report (#2306).
if rc_expect 1 "$LW_INT_RC" "$LW_INT" && rc_expect 1 "$LW_JIT_RC" "$LW_JIT"; then
    echo "  PASS: both tiers exit 1 on the uncaught error past line 65535"
else
    LW_OK=0; echo "  FAIL: exit status/sanitizer (interpreter rc=$LW_INT_RC, JIT rc=$LW_JIT_RC, want 1 and no report)"
    printf '%s\n' "$LW_INT" "$LW_JIT" | eigs_failure_output
fi
# 'what is x at 4464' must be 111 (not 222, the value that wrapped onto it).
LW_R1=$(printf '%s\n' "$LW_INT" | sed -n '1p')
LW_R2=$(printf '%s\n' "$LW_INT" | sed -n '2p')
# The error is on a line past 65535; a wrapped operand would report line %
# 65536 (a small number). The invariant is simply: reported line > 65535.
LW_ERRLINE=$(printf '%s\n' "$LW_INT" | grep -oE "Error .*:[0-9]+" | head -1 | sed "s/.*://")
if [ "$LW_R1" = "111" ] && [ "$LW_R2" = "222" ]; then
    echo "  PASS: 'what is x at L' correct past line 65535 (111, 222)"
else
    LW_OK=0; echo "  FAIL: temporal query wrapped (r1='$LW_R1' r2='$LW_R2', want 111/222)"
fi
if [ -n "$LW_ERRLINE" ] && [ "$LW_ERRLINE" -gt 65535 ]; then
    echo "  PASS: error line reported as $LW_ERRLINE (> 65535, not wrapped)"
else
    LW_OK=0; echo "  FAIL: error line wrapped ('$LW_ERRLINE', want > 65535)"
fi
if [ "$(printf '%s\n' "$LW_JIT" | sed -n '1,2p' | tr '\n' ',')" = "111,222," ]; then
    echo "  PASS: JIT tier agrees with interpreter past line 65535"
else
    LW_OK=0; echo "  FAIL: JIT/interpreter divergence past line 65535"
    printf '%s\n' "$LW_JIT" | head -3
fi
[ "$LW_OK" -eq 1 ] && PASS=$((PASS + 1)) || FAIL=$((FAIL + 1))
rm -f "$LW_FILE"

# [116] Silent-tolerance audit batch-2 (#497/#498/#499/#501/#502/#511/#512).
# Builtins that used to return a silent null/0/""/wrong-order on invalid
# input now raise a catchable error from the closed error-kind set: matmul
# (shape/type), sha256/md5/hmac (non-string), range (non-numeric + past the
# 1M cap), sort_by (non-numeric key), get_at/set_at + buf_get/buf_set (OOB
# → index_range, matching the [] operator). Each case asserts it raises (and
# the kind where it matters) plus a happy-path sanity check.
# Batch-2b (#500/#503/#504/#506/#507/#508) extends the same file: len (no-
# length type), append (non-list target), regex_match/find/replace (invalid
# pattern → value, non-string → type_mismatch), substr (negative start counts
# from the end), list_truncate (negative len → value), json_path (empty path
# segment → value).
# Batch-2c adds #495: json_decode rejects truncated / partial / trailing-
# garbage JSON (was a silent partial value; also made a genuine `null`
# indistinguishable from a parse failure).
# Batch-2d adds #505 (send to a closed channel raises value, was a silent
# drop), #490 (load_file of a missing path raises io, was stderr + null), and
# #494 (eval of a truncated expression raises a catchable parse error).
echo "[116] Silent-Tolerance Batch-2: bad input raises"
check_eigs_suite "invalid input raises instead of silent null/0/empty" \
    test_raise_on_bad_input.eigs "ALL_RAISE_TESTS_DONE"

# [117] for-in snapshots the iteration length at loop entry (#491). Mutating
# the sequence in the body is well-defined: appending no longer loops forever
# (was an unbounded loop / OOM), removing stops at the live length instead of
# reading a freed slot. Covers interpreter + JIT tiers, buffer, empty, listcomp.
echo "[117] for-in Length Snapshot (#491)"
check_eigs_suite "for-in snapshots length; body mutation is bounded + safe" \
    test_for_in_mutation.eigs "FOR_IN_MUTATION_DONE"

# [118] Any keyword works as a dot key (#542): keys creatable by literal/
# dict_set/json_decode were unreachable by `.` — read, write, chains, and
# all three parser postfix sites (IDENT chain, paren, dict literal).
echo "[118] Keyword Dot Keys (#542)"
check_eigs_suite "all keywords + chains/json/paren/literal as dot keys" \
    test_dict_keyword_keys.eigs "All tests passed"

# [119] Borrow protocol. Part A (#720): every call site that invokes a
# builtin compensates a borrowed return — the out-of-VM sites (call_eigs_fn,
# builtin_dispatch, thread_entry) had drifted from the VM's three and freed
# live values. Runs on EVERY build; the wrong answers are visible without a
# sanitizer. Part B (#548): sanitizer builds full-scan past
# VM_BORROW_SCAN_CAP and abort naming the builtin on a missed borrow —
# validated by a test-build-only planted fault. Part B SKIPs on
# release builds, where the guard is compiled out by design.
#
# The tally is derived from the block's own PASS:/FAIL: lines, never a
# hand-synced literal (#654), and a SKIP is reported WITHOUT short-
# circuiting the count — Part B's skip used to discard Part A's results,
# so a release-build protocol regression would have gone untallied.
echo "[119] Borrow Protocol (#720 all builds, #548 debug guard)"
BG_OUTPUT=$(CHILD_TALLY=borrow-guard bash "$TESTS_DIR/test_borrow_guard.sh" 2>&1)
echo "$BG_OUTPUT" | grep "SKIP:" || true
child_counts BG "$BG_OUTPUT"
TOTAL=$((TOTAL + BG_PASS + BG_FAIL))
PASS=$((PASS + BG_PASS))
FAIL=$((FAIL + BG_FAIL))
if [ "$BG_FAIL" -gt 0 ]; then
    echo "  FAIL: $BG_FAIL borrow-protocol check(s) failed"
    child_failures "$BG_OUTPUT" | head -5
else
    echo "  PASS: all $BG_PASS borrow-protocol checks"
fi
echo ""

# [23] Named parameters
echo "[23/27] Named Parameters"
NP_OUTPUT=$(./eigenscript ../tests/test_named_params.eigs 2>&1); NP_OUTPUT_RC=$?
NP_OUTPUT_N=$(derive_count "$NP_OUTPUT" "[23/27] Named Params")
if rc_ok "$NP_OUTPUT_RC" "$NP_OUTPUT" && echo "$NP_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + NP_OUTPUT_N))
    PASS=$((PASS + NP_OUTPUT_N))
    echo "  PASS: all $NP_OUTPUT_N named param checks"
else
    TOTAL=$((TOTAL + NP_OUTPUT_N))
    FAIL=$((FAIL + NP_OUTPUT_N))
    echo "  FAIL: named param tests"
    echo "$NP_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [24] Try/catch and throw
echo "[24/27] Try/Catch & Throw"
TC_OUTPUT=$(./eigenscript ../tests/test_trycatch.eigs 2>&1); TC_OUTPUT_RC=$?
TC_OUTPUT_N=$(derive_count "$TC_OUTPUT" "[24/27] Try/Catch")
if rc_ok "$TC_OUTPUT_RC" "$TC_OUTPUT" && echo "$TC_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + TC_OUTPUT_N))
    PASS=$((PASS + TC_OUTPUT_N))
    echo "  PASS: all $TC_OUTPUT_N try/catch checks"
else
    TOTAL=$((TOTAL + TC_OUTPUT_N))
    FAIL=$((FAIL + TC_OUTPUT_N))
    echo "  FAIL: try/catch tests"
    echo "$TC_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [25] Dictionaries
echo "[25/27] Dictionaries"
DI_OUTPUT=$(./eigenscript ../tests/test_dict.eigs 2>&1); DI_OUTPUT_RC=$?
DI_OUTPUT_N=$(derive_count "$DI_OUTPUT" "[25/27] Dictionaries")
if rc_ok "$DI_OUTPUT_RC" "$DI_OUTPUT" && echo "$DI_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + DI_OUTPUT_N))
    PASS=$((PASS + DI_OUTPUT_N))
    echo "  PASS: all $DI_OUTPUT_N dict checks"
else
    TOTAL=$((TOTAL + DI_OUTPUT_N))
    FAIL=$((FAIL + DI_OUTPUT_N))
    echo "  FAIL: dict tests"
    echo "$DI_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [26] Eval builtin
echo "[26/27] Eval Builtin"
EV_OUTPUT=$(./eigenscript ../tests/test_eval.eigs 2>&1); EV_OUTPUT_RC=$?
EV_OUTPUT_N=$(derive_count "$EV_OUTPUT" "[26/27] Eval")
if rc_ok "$EV_OUTPUT_RC" "$EV_OUTPUT" && echo "$EV_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + EV_OUTPUT_N))
    PASS=$((PASS + EV_OUTPUT_N))
    echo "  PASS: all $EV_OUTPUT_N eval checks"
else
    TOTAL=$((TOTAL + EV_OUTPUT_N))
    FAIL=$((FAIL + EV_OUTPUT_N))
    echo "  FAIL: eval tests"
    echo "$EV_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [27] Closures
echo "[27/27] Closures"
CL_OUTPUT=$(./eigenscript ../tests/test_closures.eigs 2>&1); CL_OUTPUT_RC=$?
CL_OUTPUT_N=$(derive_count "$CL_OUTPUT" "[27/27] Closures")
if rc_ok "$CL_OUTPUT_RC" "$CL_OUTPUT" && echo "$CL_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + CL_OUTPUT_N))
    PASS=$((PASS + CL_OUTPUT_N))
    echo "  PASS: all $CL_OUTPUT_N closure checks"
else
    TOTAL=$((TOTAL + CL_OUTPUT_N))
    FAIL=$((FAIL + CL_OUTPUT_N))
    echo "  FAIL: closure tests"
    echo "$CL_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [27b] Closure mutation (hard mode — regression coverage for #130)
echo "[27b/27] Closure Mutation"
CM_OUTPUT=$(./eigenscript ../tests/test_closure_mutation.eigs 2>&1); CM_OUTPUT_RC=$?
if rc_ok "$CM_OUTPUT_RC" "$CM_OUTPUT" && echo "$CM_OUTPUT" | grep -q "closure mutation: all passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all closure mutation checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: closure mutation tests"
    echo "$CM_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [29] Break and continue
echo "[29/31] Break & Continue"
BC_OUTPUT=$(./eigenscript ../tests/test_break_continue.eigs 2>&1); BC_OUTPUT_RC=$?
BC_OUTPUT_N=$(derive_count "$BC_OUTPUT" "[29/31] Break/Continue")
if rc_ok "$BC_OUTPUT_RC" "$BC_OUTPUT" && echo "$BC_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + BC_OUTPUT_N))
    PASS=$((PASS + BC_OUTPUT_N))
    echo "  PASS: all $BC_OUTPUT_N break/continue checks"
else
    TOTAL=$((TOTAL + BC_OUTPUT_N))
    FAIL=$((FAIL + BC_OUTPUT_N))
    echo "  FAIL: break/continue tests"
    echo "$BC_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [30] Dot-assignment (incl. compound `obj.f += e`: target evaluated once, #1250)
echo "[30/31] Dot-Assignment"
DA_OUTPUT=$(./eigenscript ../tests/test_dot_assign.eigs 2>&1); DA_OUTPUT_RC=$?
DA_OUTPUT_N=$(derive_count "$DA_OUTPUT" "[30/31] Dot-Assign")
if rc_ok "$DA_OUTPUT_RC" "$DA_OUTPUT" && echo "$DA_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + DA_OUTPUT_N))
    PASS=$((PASS + DA_OUTPUT_N))
    echo "  PASS: all $DA_OUTPUT_N dot-assign checks"
else
    TOTAL=$((TOTAL + DA_OUTPUT_N))
    FAIL=$((FAIL + DA_OUTPUT_N))
    echo "  FAIL: dot-assign tests"
    echo "$DA_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [31] Multiline collections
echo "[31/31] Multiline Collections"
ML_OUTPUT=$(./eigenscript ../tests/test_multiline.eigs 2>&1); ML_OUTPUT_RC=$?
ML_OUTPUT_N=$(derive_count "$ML_OUTPUT" "[31/31] Multiline")
if rc_ok "$ML_OUTPUT_RC" "$ML_OUTPUT" && echo "$ML_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + ML_OUTPUT_N))
    PASS=$((PASS + ML_OUTPUT_N))
    echo "  PASS: all $ML_OUTPUT_N multiline checks"
else
    TOTAL=$((TOTAL + ML_OUTPUT_N))
    FAIL=$((FAIL + ML_OUTPUT_N))
    echo "  FAIL: multiline tests"
    echo "$ML_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [33] Misc builtins
echo "[33/33] Misc Builtins"
MB_OUTPUT=$(./eigenscript ../tests/test_misc_builtins.eigs 2>&1); MB_OUTPUT_RC=$?
MB_OUTPUT_N=$(derive_count "$MB_OUTPUT" "[33/33] Misc Builtins")
if rc_ok "$MB_OUTPUT_RC" "$MB_OUTPUT" && echo "$MB_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + MB_OUTPUT_N))
    PASS=$((PASS + MB_OUTPUT_N))
    echo "  PASS: all $MB_OUTPUT_N misc builtin checks"
else
    TOTAL=$((TOTAL + MB_OUTPUT_N))
    FAIL=$((FAIL + MB_OUTPUT_N))
    echo "  FAIL: misc builtin tests"
    echo "$MB_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [35] Regex builtins
echo "[35/36] Regex"
RX_OUTPUT=$(./eigenscript ../tests/test_regex.eigs 2>&1); RX_OUTPUT_RC=$?
RX_OUTPUT_N=$(derive_count "$RX_OUTPUT" "[35/36] Regex")
if rc_ok "$RX_OUTPUT_RC" "$RX_OUTPUT" && echo "$RX_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + RX_OUTPUT_N))
    PASS=$((PASS + RX_OUTPUT_N))
    echo "  PASS: all $RX_OUTPUT_N regex checks"
else
    TOTAL=$((TOTAL + RX_OUTPUT_N))
    FAIL=$((FAIL + RX_OUTPUT_N))
    echo "  FAIL: regex tests"
    echo "$RX_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [36] Import system
echo "[36/36] Import System"
IM_OUTPUT=$(./eigenscript ../tests/test_import.eigs 2>&1); IM_OUTPUT_RC=$?
IM_OUTPUT_N=$(derive_count "$IM_OUTPUT" "[36/36] Import")
if rc_ok "$IM_OUTPUT_RC" "$IM_OUTPUT" && echo "$IM_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + IM_OUTPUT_N))
    PASS=$((PASS + IM_OUTPUT_N))
    echo "  PASS: all $IM_OUTPUT_N import checks"
else
    TOTAL=$((TOTAL + IM_OUTPUT_N))
    FAIL=$((FAIL + IM_OUTPUT_N))
    echo "  FAIL: import tests"
    echo "$IM_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi

# #821: stdlib-shadowing collision diagnostic. Resolution is project-first
# (asserted inside test_import.eigs); the warning is stderr-only, so it is
# asserted here: exactly ONE line for a collided name however many import
# statements execute (warn-once dedup), and NO line when only the stdlib
# matches. Runs in a temp dir so the probe cannot touch tree state.
SH821_DIR=$(mktemp -d)
SH821_BIN="$PWD/eigenscript"
printf 'MARKER is 42\n' > "$SH821_DIR/physics.eigs"
printf 'import physics\nimport physics\nprint of physics.MARKER\n' > "$SH821_DIR/shadow.eigs"
printf 'import math\nprint of (math.math_abs of -5)\n' > "$SH821_DIR/clean.eigs"
# Both programs run to a clean exit; their stderr is classified (#2322).
SH821_ERR=$(cd "$SH821_DIR" && "$SH821_BIN" shadow.eigs 2>&1 >/dev/null); SH821_ERR_RC=$?
SH821_WARNS=$(printf '%s\n' "$SH821_ERR" | grep -c "Warning: import 'physics'")
SH821_CLEAN_ERR=$(cd "$SH821_DIR" && "$SH821_BIN" clean.eigs 2>&1 >/dev/null); SH821_CLEAN_RC=$?
SH821_CLEAN=$(printf '%s\n' "$SH821_CLEAN_ERR" | grep -c "Warning: import")
TOTAL=$((TOTAL + 1))
if [ "$SH821_WARNS" = "1" ] && [ "$SH821_CLEAN" = "0" ] \
   && rc_ok "$SH821_ERR_RC" "$SH821_ERR" && rc_ok "$SH821_CLEAN_RC" "$SH821_CLEAN_ERR"; then
    PASS=$((PASS + 1))
    echo "  PASS: import collision warning (#821: once on shadow, none clean)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: import collision warning (#821) — shadow warnings=$SH821_WARNS (want 1, rc=$SH821_ERR_RC), clean warnings=$SH821_CLEAN (want 0, rc=$SH821_CLEAN_RC)"
    printf '%s\n' "$SH821_ERR" | head -3
fi
rm -rf "$SH821_DIR"

# #904: an INSTALLED stdlib is not a project file. The bare `<name>.eigs`
# half of import's project-first probe reaches the install roots too
# (`<prefix>/lib/eigenscript/`, `~/.local/lib/eigenscript/` — what
# `make install` writes), so on any machine that had run it, EVERY stdlib
# import reported the stdlib as shadowing itself, and the installed copy
# won over the stdlib shipped with the binary being run. CI HAD that
# configuration all along — the install-smoke leg runs install.sh, which
# writes both — and asserted nothing about it, which is why this stayed
# invisible here and was found on a second machine. HOME is the lever
# that puts the install root in front of EVERY leg, not just the one that
# installs. Asserted: no warning, the RIGHT file resolves (the planted
# install copy has no `abs`, so a wrong pick fails outright), and a real
# project shadow still warns.
SH904_DIR=$(mktemp -d)
SH904_BIN="$PWD/eigenscript"
mkdir -p "$SH904_DIR/home/.local/lib/eigenscript"
printf 'INSTALLED_COPY is 1\n' > "$SH904_DIR/home/.local/lib/eigenscript/math.eigs"
printf 'import math\nprint of (math.math_abs of -5)\n' > "$SH904_DIR/clean.eigs"
printf 'MARKER is 42\n' > "$SH904_DIR/physics.eigs"
printf 'import physics\nprint of physics.MARKER\n' > "$SH904_DIR/shadow.eigs"
# Three runs, each to a clean exit; stderr is what is classified (#2322).
SH904_OUT=$(cd "$SH904_DIR" && HOME="$SH904_DIR/home" "$SH904_BIN" clean.eigs 2>/dev/null); SH904_OUT_RC=$?
SH904_WARN_ERR=$(cd "$SH904_DIR" && HOME="$SH904_DIR/home" "$SH904_BIN" clean.eigs 2>&1 >/dev/null); SH904_WARN_RC=$?
SH904_WARNS=$(printf '%s\n' "$SH904_WARN_ERR" | grep -c "Warning: import")
SH904_SHADOW_ERR=$(cd "$SH904_DIR" && HOME="$SH904_DIR/home" "$SH904_BIN" shadow.eigs 2>&1 >/dev/null); SH904_SHADOW_RC=$?
SH904_SHADOW=$(printf '%s\n' "$SH904_SHADOW_ERR" | grep -c "Warning: import 'physics'")
TOTAL=$((TOTAL + 1))
if [ "$SH904_WARNS" = "0" ] && [ "$SH904_OUT" = "5" ] && [ "$SH904_SHADOW" = "1" ] && [ "$SH904_OUT_RC" -eq 0 ] \
   && rc_ok "$SH904_WARN_RC" "$SH904_WARN_ERR" && rc_ok "$SH904_SHADOW_RC" "$SH904_SHADOW_ERR"; then
    PASS=$((PASS + 1))
    echo "  PASS: installed stdlib is not a project file (#904)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: installed stdlib is not a project file (#904) — warnings=$SH904_WARNS (want 0), math.math_abs of -5 = '$SH904_OUT' (want 5), real-shadow warnings=$SH904_SHADOW (want 1); rc $SH904_OUT_RC/$SH904_WARN_RC/$SH904_SHADOW_RC (want 0)"
fi
rm -rf "$SH904_DIR"
echo ""

# [38] Pattern matching
echo "[38/38] Pattern Matching"
PM_OUTPUT=$(./eigenscript ../tests/test_match.eigs 2>&1); PM_OUTPUT_RC=$?
PM_OUTPUT_N=$(derive_count "$PM_OUTPUT" "[38/38] Match")
if rc_ok "$PM_OUTPUT_RC" "$PM_OUTPUT" && echo "$PM_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + PM_OUTPUT_N))
    PASS=$((PASS + PM_OUTPUT_N))
    echo "  PASS: all $PM_OUTPUT_N match checks"
else
    TOTAL=$((TOTAL + PM_OUTPUT_N))
    FAIL=$((FAIL + PM_OUTPUT_N))
    echo "  FAIL: match tests"
    echo "$PM_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [40] Pipe operator and lambdas
echo "[40/40] Pipe & Lambda"
PL_OUTPUT=$(./eigenscript ../tests/test_pipe_lambda.eigs 2>&1); PL_OUTPUT_RC=$?
PL_OUTPUT_N=$(derive_count "$PL_OUTPUT" "[40/40] Pipe/Lambda")
if rc_ok "$PL_OUTPUT_RC" "$PL_OUTPUT" && echo "$PL_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + PL_OUTPUT_N))
    PASS=$((PASS + PL_OUTPUT_N))
    echo "  PASS: all $PL_OUTPUT_N pipe/lambda checks"
else
    TOTAL=$((TOTAL + PL_OUTPUT_N))
    FAIL=$((FAIL + PL_OUTPUT_N))
    echo "  FAIL: pipe/lambda tests"
    echo "$PL_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [41] Coverage-gap builtins (split/starts_with/str_replace/env_get/
#      random_hex, cold tensor ops, streams, grad/sgd
#      rows & cols variants and 2D get/set_at)
echo "[41/47] Coverage-Gap Builtins"
CG_OUTPUT=$(./eigenscript ../tests/test_coverage_gaps.eigs 2>&1); CG_OUTPUT_RC=$?
if rc_ok "$CG_OUTPUT_RC" "$CG_OUTPUT" && echo "$CG_OUTPUT" | grep -q "All coverage-gap tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all coverage-gap checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: coverage-gap tests"
    echo "$CG_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [42] CLI / REPL integration tests (always runs — exercises main.c)
echo "[42/47] CLI & REPL"
CLI_OUTPUT=$(CHILD_TALLY=CLI bash "$TESTS_DIR/test_cli.sh" 2>&1)
child_counts CLI "$CLI_OUTPUT"
TOTAL=$((TOTAL + CLI_PASS + CLI_FAIL))
PASS=$((PASS + CLI_PASS))
FAIL=$((FAIL + CLI_FAIL))
if [ "$CLI_FAIL" -gt 0 ]; then
    echo "  FAIL: $CLI_FAIL CLI check(s) failed"
    child_failures "$CLI_OUTPUT" | head -5
else
    echo "  PASS: all $CLI_PASS CLI checks"
fi
echo ""

# #1102: reserved observer forms. Require the complete fixture population as
# well as its exit status; a partial run cannot silently reduce this section.
echo "[42a] Reserved observer forms (#1102)"
# Golden transcript (#1298): the eight child scripts' output, each under its
# own title, is tests/golden/42a.*; each child's exit status is a row, and
# each child exits nonzero when any check of its own fails. The population is
# test_report_reserved.sh's PLAN: N: the child checks it itself, and golden_add
# holds the step to it (child_plan_ok), so --bless cannot record a shortfall.
golden_begin
bash "$TESTS_DIR/test_report_reserved.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_REPORT_RC=$?
golden_add "test_report_reserved.sh"
check "test_report_reserved.sh declared plan" "$(child_plan_ok "$GOLDEN_STEP_TEXT" "$G42A_REPORT_RC" '^PASS:' '^FAIL:' && echo ok)" "ok"
check "test_report_reserved.sh exit status" "$G42A_REPORT_RC" "0"
echo ""

# #971 / R2.2: explicit strict math traps domain results; default is IEEE.
echo "Strict math mode (EIGS_STRICT domain-op raises)"
bash "$TESTS_DIR/test_strict_math.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_STRICT_MATH_RC=$?
golden_add "test_strict_math.sh"
check "test_strict_math.sh exit status" "$G42A_STRICT_MATH_RC" "0"
echo ""

# Crash-safety regressions: parser depth guard + builtin int-overflow bounds.
echo "Crash-safety regressions (parser depth + builtin overflow)"
bash "$TESTS_DIR/test_parse_depth.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_PARSE_DEPTH_RC=$?
golden_add "test_parse_depth.sh"
check "test_parse_depth.sh exit status" "$G42A_PARSE_DEPTH_RC" "0"
bash "$TESTS_DIR/test_builtin_overflow.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_BUILTIN_OVERFLOW_RC=$?
golden_add "test_builtin_overflow.sh"
check "test_builtin_overflow.sh exit status" "$G42A_BUILTIN_OVERFLOW_RC" "0"
bash "$TESTS_DIR/test_parse_caps.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_PARSE_CAPS_RC=$?
golden_add "test_parse_caps.sh"
check "test_parse_caps.sh exit status" "$G42A_PARSE_CAPS_RC" "0"
echo ""

# exit builtin: clean process exit with a code, uncatchable, leak-clean.
echo "exit builtin (code + uncatchable + leak-clean)"
bash "$TESTS_DIR/test_exit.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_EXIT_RC=$?
golden_add "test_exit.sh"
check "test_exit.sh exit status" "$G42A_EXIT_RC" "0"
echo ""

# #1845: unseekable path readers use a bounded EOF read, including tape replay.
echo "stream path readers (#1845)"
bash "$TESTS_DIR/test_stream_readers.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_STREAM_READERS_RC=$?
golden_add "test_stream_readers.sh"
check "test_stream_readers.sh exit status" "$G42A_STREAM_READERS_RC" "0"
echo ""

# #601: read_bytes_buf cap policy — over-cap raises a catchable io error
# (was a silent null masquerading as "file missing"), [path, max_bytes]
# opt-in up to the 512 MB hard ceiling, missing-file null contract, and
# the over-cap raise re-derived byte-identical under EIGS_REPLAY.
echo "read_bytes_buf cap policy (#601)"
bash "$TESTS_DIR/test_read_bytes_cap.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; G42A_READ_BYTES_CAP_RC=$?
golden_add "test_read_bytes_cap.sh"
check "test_read_bytes_cap.sh exit status" "$G42A_READ_BYTES_CAP_RC" "0"
golden_end
echo ""

# [42a] Replay tape (record/replay determinism for list/dict/buffer)
echo "[42a/47] Replay Tape"
RP_OUTPUT=$(CHILD_TALLY=REPLAY bash "$TESTS_DIR/test_replay.sh" 2>&1)
child_counts RP "$RP_OUTPUT"
TOTAL=$((TOTAL + RP_PASS + RP_FAIL))
PASS=$((PASS + RP_PASS))
FAIL=$((FAIL + RP_FAIL))
if [ "$RP_FAIL" -gt 0 ]; then
    echo "  FAIL: $RP_FAIL replay check(s) failed"
    child_failures "$RP_OUTPUT" | head -5
else
    echo "  PASS: all $RP_PASS replay checks"
fi
echo ""

# [42a2] read_line (#558): stream-safe stdin line read + record/replay
echo "[42a2] read_line (counted dynamically)"
RL_OUTPUT=$(CHILD_TALLY=READLINE bash "$TESTS_DIR/test_read_line.sh" 2>&1)
child_counts RL "$RL_OUTPUT"
TOTAL=$((TOTAL + RL_PASS + RL_FAIL))
PASS=$((PASS + RL_PASS))
FAIL=$((FAIL + RL_FAIL))
if [ "$RL_FAIL" -gt 0 ]; then
    echo "  FAIL: $RL_FAIL read_line check(s) failed"
    child_failures "$RL_OUTPUT" | head -5
else
    echo "  PASS: all $RL_PASS read_line checks"
fi
echo ""

# [42b] --test --trace-on-fail (#394): every failure is a replayable tape
echo "[42b] Trace-on-fail"
TOF_OUTPUT=$(CHILD_TALLY=Results bash "$TESTS_DIR/test_trace_on_fail.sh" 2>&1)
child_counts TOF "$TOF_OUTPUT"
TOTAL=$((TOTAL + TOF_PASS + TOF_FAIL))
PASS=$((PASS + TOF_PASS))
FAIL=$((FAIL + TOF_FAIL))
if [ "$TOF_FAIL" -gt 0 ]; then
    echo "  FAIL: $TOF_FAIL trace-on-fail check(s) failed"
    child_failures "$TOF_OUTPUT" | head -5
else
    echo "  PASS: all $TOF_PASS trace-on-fail checks"
fi
echo ""

# [42f] Tape stepper (#418 eigsdap v1: --step forward/back, bindings +
# trajectory labels, breakpoints, jumps, #411 version refusals)
echo "[42f] Tape Stepper"
ST_OUTPUT=$(CHILD_TALLY=STEP bash "$TESTS_DIR/test_step.sh" 2>&1)
child_counts ST "$ST_OUTPUT"
TOTAL=$((TOTAL + ST_PASS + ST_FAIL))
PASS=$((PASS + ST_PASS))
FAIL=$((FAIL + ST_FAIL))
if [ "$ST_FAIL" -gt 0 ]; then
    echo "  FAIL: $ST_FAIL stepper check(s) failed"
    child_failures "$ST_OUTPUT" | head -5
else
    echo "  PASS: all $ST_PASS stepper checks"
fi
echo ""

# [42g] --bundle (#413): single-file distribution — script + eigs_modules +
# stdlib in one executable; tape-attached bundles replay byte-identically.
echo "[42g] Bundle"
BN_OUTPUT=$(CHILD_TALLY=BUNDLE bash "$TESTS_DIR/test_bundle.sh" 2>&1)
child_counts BN "$BN_OUTPUT"
TOTAL=$((TOTAL + BN_PASS + BN_FAIL))
PASS=$((PASS + BN_PASS))
FAIL=$((FAIL + BN_FAIL))
if [ "$BN_FAIL" -gt 0 ]; then
    echo "  FAIL: $BN_FAIL bundle check(s) failed"
    child_failures "$BN_OUTPUT" | head -5
else
    echo "  PASS: all $BN_PASS bundle checks"
fi
echo ""

# [42h] #1142/#1143: the trace tape under threads and states. PINNED totals —
# "at least one check passed" is satisfied by a gate reduced to a single echo.
echo "[42h] Trace tape MT (#1142/#1143)"
TMT_OUTPUT=$(CHILD_TALLY=TRACE_MT bash "$TESTS_DIR/test_trace_mt.sh" 2>&1); TMT_RC=$?
child_counts TMT "$TMT_OUTPUT"
if child_plan_ok "$TMT_OUTPUT" "$TMT_RC" "^(  )?PASS:" "^(  )?FAIL:"; then
    TOTAL=$((TOTAL + TMT_PASS))
    PASS=$((PASS + TMT_PASS))
    echo "  PASS: all $TMT_PASS tape-MT checks"
else
    if [ "$TMT_FAIL" -eq 0 ]; then TMT_FAIL=1; fi
    TOTAL=$((TOTAL + TMT_PASS + TMT_FAIL))
    PASS=$((PASS + TMT_PASS))
    FAIL=$((FAIL + TMT_FAIL))
    echo "  FAIL: tape-MT (live rc=$TMT_RC $TMT_PASS/${CHILD_PLAN:-no-plan})"
    child_failures "$TMT_OUTPUT" | head -5
fi
echo ""

# [42i] #1141: a dict key written by a worker must outlive the worker. PINNED
# totals for the same reason [42h] pins them — "at least one check passed" is
# satisfied by a gate reduced to a single echo (mechanical-gates §37).
echo "[42i] Dict keys across threads (#1141)"
DKM_OUTPUT=$(CHILD_TALLY=DICT_KEYS_MT bash "$TESTS_DIR/test_dict_keys_mt.sh" 2>&1); DKM_RC=$?
child_counts DKM "$DKM_OUTPUT"
if child_plan_ok "$DKM_OUTPUT" "$DKM_RC" "^(  )?PASS:" "^(  )?FAIL:"; then
    TOTAL=$((TOTAL + DKM_PASS))
    PASS=$((PASS + DKM_PASS))
    echo "  PASS: all $DKM_PASS dict-key-MT checks"
else
    if [ "$DKM_FAIL" -eq 0 ]; then DKM_FAIL=1; fi
    TOTAL=$((TOTAL + DKM_PASS + DKM_FAIL))
    PASS=$((PASS + DKM_PASS))
    FAIL=$((FAIL + DKM_FAIL))
    echo "  FAIL: dict-key-MT (live rc=$DKM_RC $DKM_PASS/${CHILD_PLAN:-no-plan})"
    child_failures "$DKM_OUTPUT" | head -5
fi
echo ""

# [42j] #1144: load_file/import from a spawned worker. PINNED totals, same
# reason [42i] pins them.
echo "[42j] Loader under concurrency (#1144)"
LMT_OUTPUT=$(CHILD_TALLY=LOADER_MT bash "$TESTS_DIR/test_loader_mt.sh" 2>&1); LMT_RC=$?
child_counts LMT "$LMT_OUTPUT"
if child_plan_ok "$LMT_OUTPUT" "$LMT_RC" "^(  )?PASS:" "^(  )?FAIL:"; then
    TOTAL=$((TOTAL + LMT_PASS))
    PASS=$((PASS + LMT_PASS))
    echo "  PASS: all $LMT_PASS loader-MT checks"
else
    if [ "$LMT_FAIL" -eq 0 ]; then LMT_FAIL=1; fi
    TOTAL=$((TOTAL + LMT_PASS + LMT_FAIL))
    PASS=$((PASS + LMT_PASS))
    FAIL=$((FAIL + LMT_FAIL))
    echo "  FAIL: loader-MT (live rc=$LMT_RC $LMT_PASS/${CHILD_PLAN:-no-plan})"
    child_failures "$LMT_OUTPUT" | head -5
fi
echo ""

# [42k] #1145: the observer arming sets under concurrency — the spawn shape
# AND the two-embed-state shape (which has no spawn, so no spawn-time
# widening can reach it). PINNED totals.
echo "[42k] Observer arming sets under concurrency (#1145)"
AMT_OUTPUT=$(CHILD_TALLY=ARMING_MT bash "$TESTS_DIR/test_arming_mt.sh" 2>&1); AMT_RC=$?
child_counts AMT "$AMT_OUTPUT"
if child_plan_ok "$AMT_OUTPUT" "$AMT_RC" "^(  )?PASS:" "^(  )?FAIL:"; then
    TOTAL=$((TOTAL + AMT_PASS))
    PASS=$((PASS + AMT_PASS))
    echo "  PASS: all $AMT_PASS arming-MT checks"
else
    if [ "$AMT_FAIL" -eq 0 ]; then AMT_FAIL=1; fi
    TOTAL=$((TOTAL + AMT_PASS + AMT_FAIL))
    PASS=$((PASS + AMT_PASS))
    FAIL=$((FAIL + AMT_FAIL))
    echo "  FAIL: arming-MT (live rc=$AMT_RC $AMT_PASS/${CHILD_PLAN:-no-plan})"
    child_failures "$AMT_OUTPUT" | head -5
fi
echo ""

# [42l] #1146 + #1161: thread-handle claim/generation/full-table, and the
# module-env lock predicate. PINNED totals, same reason [42i]-[42k] pin them:
# a silently shrunk row count reads as green.
echo "[42l] Thread handles + module-env lock under concurrency (#1146, #1161)"
HMT_OUTPUT=$(CHILD_TALLY=HANDLES_MT bash "$TESTS_DIR/test_handles_mt.sh" 2>&1); HMT_RC=$?
child_counts HMT "$HMT_OUTPUT"
if child_plan_ok "$HMT_OUTPUT" "$HMT_RC" "^(  )?PASS:" "^(  )?FAIL:"; then
    TOTAL=$((TOTAL + HMT_PASS))
    PASS=$((PASS + HMT_PASS))
    echo "  PASS: all $HMT_PASS handle-MT checks"
else
    if [ "$HMT_FAIL" -eq 0 ]; then HMT_FAIL=1; fi
    TOTAL=$((TOTAL + HMT_PASS + HMT_FAIL))
    PASS=$((PASS + HMT_PASS))
    FAIL=$((FAIL + HMT_FAIL))
    echo "  FAIL: handle-MT (live rc=$HMT_RC $HMT_PASS/${CHILD_PLAN:-no-plan})"
    child_failures "$HMT_OUTPUT" | head -5
fi
echo ""

# [42c] REPL (#392): piped transcript byte-exact + pty-driven line editor
echo "[42c] REPL editor & piped transcript"
RE_OUTPUT=$(bash "$TESTS_DIR/test_repl.sh" 2>&1)
child_counts RE "$RE_OUTPUT"
TOTAL=$((TOTAL + RE_PASS + RE_FAIL))
PASS=$((PASS + RE_PASS))
FAIL=$((FAIL + RE_FAIL))
if [ "$RE_FAIL" -gt 0 ]; then
    echo "  FAIL: $RE_FAIL REPL check(s) failed"
    child_failures "$RE_OUTPUT" | head -5
else
    echo "  PASS: all $RE_PASS REPL checks"
fi
echo ""

echo "[loop-halting] opt-in observer-stall classifier"
LH_OUTPUT=$(bash "$TESTS_DIR/test_loop_halting.sh" 2>&1)
child_counts LH "$LH_OUTPUT"
TOTAL=$((TOTAL + LH_PASS + LH_FAIL))
PASS=$((PASS + LH_PASS))
FAIL=$((FAIL + LH_FAIL))
if [ "$LH_FAIL" -gt 0 ]; then
    echo "  FAIL: $LH_FAIL loop-halting check(s) failed"
    child_failures "$LH_OUTPUT" | head -8
else
    echo "  PASS: all $LH_PASS loop-halting checks"
fi
echo ""

# [42b] Softmax numerical guard (always runs — uses core tensor builtins)
echo "[42b/47] Softmax Guard"
SG_OUTPUT=$(./eigenscript ../tests/test_softmax_guard.eigs 2>&1); SG_OUTPUT_RC=$?
if rc_ok "$SG_OUTPUT_RC" "$SG_OUTPUT" && echo "$SG_OUTPUT" | grep -q "All softmax-guard tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all softmax-guard checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: softmax-guard tests"
    echo "$SG_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [42c] IEEE arithmetic and the independent finite data-reader boundaries
echo "[42c/47] Numeric Guard"
# R2.2: default arithmetic keeps IEEE results and status; N10 text and N13 data refusals remain.
NG_OUTPUT=$(suite_program_run test_numeric_guard.eigs ./eigenscript ../tests/test_numeric_guard.eigs 2>&1); NG_OUTPUT_RC=$?
NGF_OUTPUT=$(CHILD_TALLY=NUMERIC_FLAGS bash "$TESTS_DIR/test_numeric_guard_flags.sh" 2>&1); NGF_OUTPUT_RC=$?
child_counts NGF "$NGF_OUTPUT"
TOTAL=$((TOTAL + 1 + NGF_PASS + NGF_FAIL))
PASS=$((PASS + NGF_PASS))
FAIL=$((FAIL + NGF_FAIL))
if rc_ok "$NG_OUTPUT_RC" "$NG_OUTPUT" && echo "$NG_OUTPUT" | grep -q "All numeric-guard tests passed"; then
    PASS=$((PASS + 1))
    if [ "$NGF_FAIL" -gt 0 ]; then
        echo "  FAIL: $NGF_FAIL fresh-process flag probes (rc=$NGF_OUTPUT_RC)"
        printf '%s\n' "$NGF_OUTPUT"
    else
        echo "  PASS: all numeric-guard checks ($NGF_PASS fresh-process flag probes)"
    fi
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: numeric-guard tests"
    echo "$NG_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
    echo "$NGF_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [42c] Stdlib fixes (math.math_dot bounds, test.assert_near types, template no-reinterpretation, text/int-vector builders)
echo "[42d/47] Stdlib Fixes"
# R2.2: log10/log2 retain IEEE domain results (SF101/SF102).
SF_OUTPUT=$(suite_program_run test_stdlib_fixes.eigs ./eigenscript ../tests/test_stdlib_fixes.eigs 2>&1); SF_OUTPUT_RC=$?
if rc_ok "$SF_OUTPUT_RC" "$SF_OUTPUT" && echo "$SF_OUTPUT" | grep -q "All stdlib-fix tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all stdlib-fix checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: stdlib-fix tests"
    echo "$SF_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [42e] Executable-relative stdlib resolution from external projects
echo "[42e/47] Executable-Relative Stdlib"
EXT_HOME=$(mktemp -d /tmp/eigs_ext_home_XXXXXX)
EXT_DIR=$(mktemp -d /tmp/eigs_ext_project_XXXXXX)
EXT_SCRIPT="$EXT_DIR/external_stdlib.eigs"
EIGENSCRIPT_EXE="$PWD/eigenscript"
cat > "$EXT_SCRIPT" <<'PROBE'
load_file of "lib/text_builder.eigs"
b is text_builder_new of null
text_builder_append_line of [b, "external stdlib ok"]
print of (text_builder_to_string of b)
PROBE
EXT_STATUS=0
EXT_OUTPUT=$(cd "$EXT_DIR" && HOME="$EXT_HOME" "$EIGENSCRIPT_EXE" "$EXT_SCRIPT" 2>&1) || EXT_STATUS=$?
rm -rf "$EXT_HOME" "$EXT_DIR"
if [ "$EXT_STATUS" -eq 0 ] && echo "$EXT_OUTPUT" | grep -q "external stdlib ok"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: executable-relative stdlib load"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: executable-relative stdlib load"
    echo "$EXT_OUTPUT" | grep -iE "load_file|assert|error|FAIL" | head -5
fi
echo ""

# [43] Extra error-path coverage (always runs)
echo "[43/47] Error-Path Extras"
EE_OUTPUT=$(./eigenscript ../tests/test_error_extra.eigs 2>&1); EE_OUTPUT_RC=$?
if rc_ok "$EE_OUTPUT_RC" "$EE_OUTPUT" && echo "$EE_OUTPUT" | grep -q "All error_extra tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all error-path checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: error-path tests"
    echo "$EE_OUTPUT" | grep -iE "assert|error" | head -5
fi
echo ""

# [43a2] Builtin argument-validation error paths (builtins.c arg guards)
echo "[43a2] Builtin Argument Errors"
check_eigs_suite "builtin argument errors" test_builtin_errors.eigs "All builtin_errors tests passed"
check_eigs_suite "module-boundary write insulation (#373)" test_module_scope.eigs "All module-scope tests passed"
check_eigs_suite "import top-level scope insulation vs load_file current-scope contract (#589)" test_import_toplevel_scope.eigs "All import top-level scope tests passed"
check_eigs_suite "module namespace is a LIVE VIEW of the module env (#1057)" test_module_live_view.eigs "All tests passed"
check_eigs_suite "module builtins isolated from the importer's rebinding; builtin layer sealed (#1388)" test_module_builtin_isolation.eigs "All tests passed"

# [43a3] EigenStore header-validation / corruption error paths (ext_store.c)
echo "[43a3] Store Corruption Errors"
check_eigs_suite "store corruption errors" test_store_corruption.eigs "All store_corruption tests passed"
echo ""

# [43b] Eval-recursion-depth guard (runaway recursion → runtime error)
echo "[43b/47] Recursion Guard"
RG_OUTPUT=$(./eigenscript ../tests/test_recursion_guard.eigs 2>&1); RG_OUTPUT_RC=$?
if rc_ok "$RG_OUTPUT_RC" "$RG_OUTPUT" && echo "$RG_OUTPUT" | grep -q "All recursion-guard tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all recursion-guard checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: recursion-guard tests"
    echo "$RG_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [43c] Auth stdlib bearer parsing
echo "[43c/47] Auth Stdlib"
AUTH_OUTPUT=$(./eigenscript ../tests/test_auth.eigs 2>&1); AUTH_OUTPUT_RC=$?
if rc_ok "$AUTH_OUTPUT_RC" "$AUTH_OUTPUT" && echo "$AUTH_OUTPUT" | grep -q "All auth tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all auth checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: auth tests"
    echo "$AUTH_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [43d] HTTP client URL safety
echo "[43d/47] HTTP Client Security"
HCS_OUTPUT=$(./eigenscript ../tests/test_http_client_security.eigs 2>&1); HCS_OUTPUT_RC=$?
if rc_ok "$HCS_OUTPUT_RC" "$HCS_OUTPUT" && echo "$HCS_OUTPUT" | grep -q "All http client security tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all HTTP client security checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: HTTP client security tests"
    echo "$HCS_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [44] HTTP extension builtins. Each HTTP sublabel owns its transcript,
# including an explicit availability transcript on hosted release builds.
# Keep the planner's original HTTP group atomic: the sibling labels share
# this established capability probe and the availability helper.
echo "[44/47] HTTP Builtins"
golden_variant; HTTP_VARIANT_RC=$?
HTTP_MISSING_TOOLS=
if [ "${GOLDEN_VARIANT:-}" = server ]; then
    for tool in curl python3; do
        command -v "$tool" >/dev/null 2>&1 || HTTP_MISSING_TOOLS="${HTTP_MISSING_TOOLS:+$HTTP_MISSING_TOOLS }$tool"
    done
fi
if [ -n "$HTTP_MISSING_TOOLS" ]; then
    check "HTTP group requires $HTTP_MISSING_TOOLS on PATH" missing available
else
http_golden_unavailable() {
    golden_skip "binary built without EIGENSCRIPT_EXT_HTTP" > "$GOLDEN_STEP_OUT"
    cat "$GOLDEN_STEP_OUT"
    golden_add "HTTP availability"
    if [ "$HTTP_VARIANT_RC" -ne 0 ]; then check "HTTP hosted-variant probe exit status" "$HTTP_VARIANT_RC" "0"; fi
}

golden_begin --by-variant
if [ "${GOLDEN_VARIANT:-}" = server ]; then
    ./eigenscript ../tests/test_http.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; HTTP_OUTPUT_RC=$?
    golden_add "test_http.eigs"
    check_program_status "test_http.eigs exit status" "$HTTP_OUTPUT_RC" "$GOLDEN_STEP_TEXT"
else
    http_golden_unavailable
fi
golden_end
echo ""

# [45] Preserve the child's partial populations when an optional tool is
# absent; the availability key identifies the raw PASS/SKIP branch.
echo "[45/47] HTTP Server Integration"
golden_begin --by-variant
if [ "${GOLDEN_VARIANT:-}" = server ]; then
    HTTP_TIMEOUT=0; command -v timeout >/dev/null 2>&1 && HTTP_TIMEOUT=1
    HTTP_TELEMETRY="$GOLDEN_WORK/http-telemetry.log"; : > "$HTTP_TELEMETRY"
    EIGS_HTTP_TELEMETRY_FILE="$HTTP_TELEMETRY" bash "$TESTS_DIR/test_http_server.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; HS_RC=$?
    HTTP_SYMLINK=1
    # This reports the outcome of the child's filesystem capability attempt,
    # not a second probe with a different directory or permissions.
    if grep -qF 'SKIP: HS06b (could not create symlink)' "$GOLDEN_STEP_OUT"; then HTTP_SYMLINK=0; fi
    golden_availability_key "curl1-timeout$HTTP_TIMEOUT-symlink$HTTP_SYMLINK"
    golden_add "test_http_server.sh"
    cat "$HTTP_TELEMETRY"
    check "test_http_server.sh exit status" "$HS_RC" "0"
else
    http_golden_unavailable
fi
golden_end
echo ""

# [45a] Latency evidence is emitted by its producer into a separate log;
# the canonical transcript retains every check and the two optional SKIPs.
echo "[45a/47] HTTP Readiness and Response Headers"
golden_begin --by-variant
if [ "${GOLDEN_VARIANT:-}" = server ]; then
    HTTP_CC=0; command -v cc >/dev/null 2>&1 && HTTP_CC=1
    HTTP_LINUX=0; [ "$(uname -s)" = Linux ] && HTTP_LINUX=1
    golden_availability_key "cc$HTTP_CC-linux$HTTP_LINUX"
    HTTP_TELEMETRY="$GOLDEN_WORK/http-telemetry.log"; : > "$HTTP_TELEMETRY"
    EIGS_HTTP_TELEMETRY_FILE="$HTTP_TELEMETRY" bash "$TESTS_DIR/test_http_readiness.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; HR_RC=$?
    golden_add "test_http_readiness.sh"
    cat "$HTTP_TELEMETRY"
    check "test_http_readiness.sh exit status" "$HR_RC" "0"
else
    http_golden_unavailable
fi
golden_end
echo ""

# [45b] The #988 wrapper retains exit/vacuity authority: bash stays the
# command word. A retry's actual port remains visible in the telemetry log.
echo "[45b/47] HTTP slow-loris hardening"
golden_begin --by-variant
if [ "${GOLDEN_VARIANT:-}" = server ]; then
    golden_availability_key python1
    HTTP_TELEMETRY="$GOLDEN_WORK/http-telemetry.log"; : > "$HTTP_TELEMETRY"
    EIGS_HTTP_TELEMETRY_FILE="$HTTP_TELEMETRY" bash "$TESTS_DIR/test_http_slowloris.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; SL_RC=$?
    golden_add "test_http_slowloris.sh"
    cat "$HTTP_TELEMETRY"
    check "test_http_slowloris.sh exit status" "$SL_RC" "0"
else
    http_golden_unavailable
fi
golden_end
echo ""

# [45c] Intrinsic gate machinery stays live, as the selection record permits.
# Its measured RSS/heap thresholds are an oracle, not expected program bytes.
echo "[45c/47] HTTP per-request leak gate (RSS growth)"
if [ "${GOLDEN_VARIANT:-}" = server ]; then
    RSS_OUTPUT=$(CHILD_TALLY=HTTP_RSS bash "$TESTS_DIR/test_http_rss_growth.sh" 2>&1)
    child_counts RSS "$RSS_OUTPUT"
    TOTAL=$((TOTAL + RSS_PASS + RSS_FAIL))
    PASS=$((PASS + RSS_PASS))
    FAIL=$((FAIL + RSS_FAIL))
    if [ "$RSS_FAIL" -gt 0 ]; then
        echo "  FAIL: $RSS_FAIL HTTP RSS-growth check(s) failed"
        child_failures "$RSS_OUTPUT" | head -5
    elif [ "$RSS_PASS" -eq 0 ]; then
        # Print WHY nothing ran. "PASS: all checks" reads as a pass while
        # meaning the gate never executed — the skip is legitimate (sanitizer
        # build, no curl, no procfs) but it must not look like coverage.
        rss_skip_line=$(echo "$RSS_OUTPUT" | grep "SKIP:" | head -1)
        section_skip "$rss_skip_line"
    else
        echo "  PASS: all $RSS_PASS HTTP RSS-growth checks"
    fi
    echo ""
else
    section_skip "binary built without EIGENSCRIPT_EXT_HTTP"
    echo ""
fi
unset -f http_golden_unavailable
fi

# [46] Database extension (probe-gated)
DB_PROBE_FILE=$(mktemp /tmp/eigs_db_probe_XXXXXX.eigs)
cat > "$DB_PROBE_FILE" <<'PROBE'
try:
    r is db_connect of null
    print of "probed"
catch problem:
    print of problem.message
PROBE
# The probe runs inside try/catch, so it exits 0 whether or not the builtin
# exists, and its own run is judged (#2322): a probe that dies is a FAIL
# in its section, not a silent skip (the [132a] pattern).
DB_PROBE_OUT=$(./eigenscript "$DB_PROBE_FILE" 2>&1); DB_PROBE_RC=$?
rm -f "$DB_PROBE_FILE"

echo "[46/47] DB Builtins"
if ! rc_ok "$DB_PROBE_RC" "$DB_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [46/47] the capability probe did not run cleanly (rc=$DB_PROBE_RC)"
    printf '%s\n' "$DB_PROBE_OUT" | sed 's/^/      /' | head -10
    echo ""
elif ! echo "$DB_PROBE_OUT" | grep -Eq "undefined variable|capability unavailable"; then
    DB_OUTPUT=$(./eigenscript ../tests/test_db.eigs 2>&1); DB_OUTPUT_RC=$?
    if rc_ok "$DB_OUTPUT_RC" "$DB_OUTPUT" && echo "$DB_OUTPUT" | grep -q "All db tests passed"; then
        TOTAL=$((TOTAL + 1))
        PASS=$((PASS + 1))
        if echo "$DB_OUTPUT" | grep -q "live-DB checks skipped"; then
            echo "  PASS: all DB builtin checks (live-DB checks skipped: no connection)"
        else
            echo "  PASS: all DB builtin checks + 7 live-DB round-trip checks"
        fi
    else
        TOTAL=$((TOTAL + 1))
        FAIL=$((FAIL + 1))
        echo "  FAIL: DB builtin tests"
        echo "$DB_OUTPUT" | grep -iE "assert|error" | head -5
    fi
    echo ""
else
    section_skip "binary built without EIGENSCRIPT_EXT_DB"
    echo ""
fi

# [48] Large-buffer regression tests — exercise strbuf growth paths
# that replaced the fixed MAX_STR stack arrays in v0.8.0. Each row pins its
# program's own count line (#2322): a file that lost tests still prints
# "All tests passed.", so the marker alone cannot see it.
echo "[48a] Large Strings"
LS_OUTPUT=$(./eigenscript "$TESTS_DIR/test_large_strings.eigs" 2>&1)
LS_RC=$?
if rc_ok "$LS_RC" "$LS_OUTPUT" && echo "$LS_OUTPUT" | grep -qxF "All tests passed." \
   && grep -qxF "Tests: 4 | Pass: 4 | Fail: 0" <<< "$LS_OUTPUT"; then
    TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
    echo "  PASS: all large-string checks"
else
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: large-string checks"; echo "$LS_OUTPUT" | grep FAIL | head -3
fi

echo "[48b] F-String Large"
FL_OUTPUT=$(./eigenscript "$TESTS_DIR/test_fstring_large.eigs" 2>&1)
FL_RC=$?
if rc_ok "$FL_RC" "$FL_OUTPUT" && echo "$FL_OUTPUT" | grep -qxF "All tests passed." \
   && grep -qxF "Tests: 3 | Pass: 3 | Fail: 0" <<< "$FL_OUTPUT"; then
    TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
    echo "  PASS: all f-string-large checks"
else
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: f-string-large checks"; echo "$FL_OUTPUT" | grep FAIL | head -3
fi

echo "[48c] Regex Large"
RL_OUTPUT=$(./eigenscript "$TESTS_DIR/test_regex_large.eigs" 2>&1)
RL_RC=$?
if rc_ok "$RL_RC" "$RL_OUTPUT" && echo "$RL_OUTPUT" | grep -qxF "All tests passed." \
   && grep -qxF "Tests: 3 | Pass: 3 | Fail: 0" <<< "$RL_OUTPUT"; then
    TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
    echo "  PASS: all regex-large checks"
else
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: regex-large checks"; echo "$RL_OUTPUT" | grep FAIL | head -3
fi

echo "[48d] JSON Large"
JL_OUTPUT=$(./eigenscript "$TESTS_DIR/test_json_large.eigs" 2>&1)
JL_RC=$?
if rc_ok "$JL_RC" "$JL_OUTPUT" && echo "$JL_OUTPUT" | grep -qxF "All tests passed." \
   && grep -qxF "Tests: 6 | Pass: 6 | Fail: 0" <<< "$JL_OUTPUT"; then
    TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
    echo "  PASS: all json-large checks"
else
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: json-large checks"; echo "$JL_OUTPUT" | grep FAIL | head -3
fi
echo ""

# I/O builtins + join + refcount GC
echo "[49] I/O Builtins & GC"
IO_OUTPUT=$(./eigenscript ../tests/test_io_builtins.eigs 2>&1); IO_OUTPUT_RC=$?
IO_OUTPUT_N=$(derive_count "$IO_OUTPUT" "[49] I/O Builtins")
if rc_ok "$IO_OUTPUT_RC" "$IO_OUTPUT" && echo "$IO_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + IO_OUTPUT_N))
    PASS=$((PASS + IO_OUTPUT_N))
    echo "  PASS: all $IO_OUTPUT_N I/O + GC checks"
else
    TOTAL=$((TOTAL + IO_OUTPUT_N))
    FAIL=$((FAIL + IO_OUTPUT_N))
    echo "  FAIL: I/O builtins tests"
    echo "$IO_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [50] Bitwise operations
echo "[50] Bitwise Operations"
BW_OUTPUT=$(./eigenscript ../tests/test_bitwise.eigs 2>&1); BW_OUTPUT_RC=$?
BW_OUTPUT_N=$(derive_count "$BW_OUTPUT" "[50] Bitwise")
if rc_ok "$BW_OUTPUT_RC" "$BW_OUTPUT" && echo "$BW_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + BW_OUTPUT_N))
    PASS=$((PASS + BW_OUTPUT_N))
    echo "  PASS: all $BW_OUTPUT_N bitwise checks"
else
    TOTAL=$((TOTAL + BW_OUTPUT_N))
    FAIL=$((FAIL + BW_OUTPUT_N))
    echo "  FAIL: bitwise tests"
    echo "$BW_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [50b] Hex integer literals (lexed, not strtod — the freestanding profile
# has no hex strtod path, so this form must never regress to delegation)
echo "[50b] Hex Integer Literals (checks + rejects)"
check_eigs_suite "hex literals: 0x/0X forms, case, adjacency, arithmetic" \
    "test_hex_literals.eigs" "HEX_LITERALS_ALL_PASS"
# Hex-float forms and a bare prefix must be LOUD parse errors on every
# profile — strtod must never see a hex prefix (glibc would quietly
# parse 0x1p4 / 0x.8 while the freestanding mini_strtod cannot).
for bad in '0x1p4' '0x.8' '0x'; do
    TOTAL=$((TOTAL + 1))
    printf 'x is %s\nprint of (str of x)\n' "$bad" > /tmp/eigs_hex_reject.eigs
    if ./eigenscript /tmp/eigs_hex_reject.eigs </dev/null >/dev/null 2>&1; then
        FAIL=$((FAIL + 1))
        echo "  FAIL: '$bad' parsed (must be a loud parse error)"
    else
        PASS=$((PASS + 1))
        echo "  PASS: '$bad' rejected loudly"
    fi
done
rm -f /tmp/eigs_hex_reject.eigs
echo ""

# [50c] Checksum library (CRC-32 / Adler-32 / sum8 over strings+buffers)
echo "[50c] Checksums"
check_eigs_suite "checksums: published vectors + buffer/string equivalence" \
    "test_checksum.eigs" "CHECKSUM_ALL_PASS"
echo ""

# [50d] Datetime civil math (pure half of lib/datetime.eigs)
echo "[50d] Datetime Civil Math"
check_eigs_suite "civil days/epoch round-trips + leap edges vs references" \
    "test_datetime_civil.eigs" "DATETIME_CIVIL_ALL_PASS"
echo ""

# [50e-50i] Stdlib backlog train: bcd, wait_until, hexdump, harness, observer_slots
echo "[50e] BCD Codec"
check_eigs_suite "bcd: round-trips + loud invalid-nibble/fraction rejection" \
    "test_bcd.eigs" "BCD_ALL_PASS"
echo ""

echo "[50f] wait_until"
check_eigs_suite "functional.wait_until: success timing, timeout, sleep cadence" \
    "test_wait_until.eigs" "WAIT_UNTIL_ALL_PASS"
echo ""

echo "[50g] hexdump"
check_eigs_suite "format.hexdump: exact rows, offsets, buffer/string parity" \
    "test_hexdump.eigs" "HEXDUMP_ALL_PASS"
echo ""

echo "[50h] Harness"
check_eigs_suite "harness: count-and-continue, throwing finish, reset" \
    "test_harness.eigs" "HARNESS_ALL_PASS"
echo ""

echo "[50i] Observer Slots"
check_eigs_suite "observer_slots: trajectories through slot dispatch, independence, verdict()" \
    "test_observer_slots.eigs" "OBSERVER_SLOTS_ALL_PASS"
echo ""

echo "[50j] Trajectory Contracts"
check_eigs_suite "contract: require/ensure + expect_converging/monotone/invariant_stable, value-channel divergence catch, scalar guard" \
    "test_contract.eigs" "CONTRACT_ALL_PASS"
echo ""

echo "[50j2] Observer pair #421/#422: raw-step signals + trajectory snapshots"
check_eigs_suite "value-channel diverging/sub-deadband oscillation, trajectory-of/classify across call boundaries, expect_regime" \
    "test_trajectory.eigs" "TRAJECTORY_ALL_PASS"
echo ""

echo "[50j3] report_value convergence classification (#674)"
check_eigs_suite "slow geometric decay converges (not diverging), geometric/linear growth still diverging" \
    "test_report_value_convergence.eigs" "REPORT_VALUE_CONVERGENCE_ALL_PASS"
echo ""

echo "[50j4] Large-container observer (#706)"
check_eigs_suite "large containers: growth stays gray-band, a change past any sample cap is seen, size term exact" \
    "test_observer_large.eigs" "OBSERVER_LARGE_ALL_PASS"
echo ""

echo "[50j6] Entropy stops at a reference (#685)"
check_eigs_suite "a reference contributes its size term, never its contents" \
    "test_entropy_reference_stop.eigs" "ENTROPY_REF_STOP_ALL_PASS"
echo ""

echo "[50k] UTF-8 codepoints"
check_eigs_suite "utf8: decode/len/at/char_at over byte strings + structural validation (published vectors)" \
    "test_utf8.eigs" "UTF8_ALL_PASS"
echo ""

echo "[50l] Numeric validators"
check_eigs_suite "validate.is_number/is_integer: a decimal string needs a digit (#1235)" \
    "test_validate.eigs" "VALIDATE_ALL_PASS"
echo ""

# [51] Unobserved block
echo "[51] Unobserved Block"
UN_OUTPUT=$(./eigenscript ../tests/test_unobserved.eigs 2>&1); UN_OUTPUT_RC=$?
UN_OUTPUT_N=$(derive_count "$UN_OUTPUT" "[51] Unobserved")
if rc_ok "$UN_OUTPUT_RC" "$UN_OUTPUT" && echo "$UN_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + UN_OUTPUT_N))
    PASS=$((PASS + UN_OUTPUT_N))
    echo "  PASS: all $UN_OUTPUT_N unobserved checks"
else
    TOTAL=$((TOTAL + UN_OUTPUT_N))
    FAIL=$((FAIL + UN_OUTPUT_N))
    echo "  FAIL: unobserved tests"
    echo "$UN_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [51a] #1049: `unobserved:` is verdict-neutral for the value channel. An
# elided scalar assignment still lands in the value window (O(1)); only the
# entropy walk is skipped. Both issue measurements (elided initialiser at the
# window-fill boundary; one mid-stream elision) compare whole verdict streams,
# on the fn-local slot path, the name path and the JIT-hot path.
echo "[51a] Unobserved Verdict Neutrality (#1049)"
check_eigs_suite "unobserved: elided samples still enter the value window; entropy channel still elided (#1049)" \
    test_unobserved_neutral.eigs "All tests passed"
echo ""

# [52] Stream I/O
echo "[52] Stream Tensor I/O"
# #1361 EIGS_STRICT=0: pins stream_open of wrong-typed args answering 0.
SI_OUTPUT=$(suite_program_run test_stream_io.eigs ./eigenscript ../tests/test_stream_io.eigs 2>&1); SI_OUTPUT_RC=$?
SI_OUTPUT_N=$(derive_count "$SI_OUTPUT" "[52] Stream Tensor I/O")
if rc_ok "$SI_OUTPUT_RC" "$SI_OUTPUT" && echo "$SI_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + SI_OUTPUT_N))
    PASS=$((PASS + SI_OUTPUT_N))
    echo "  PASS: all $SI_OUTPUT_N stream I/O checks"
else
    TOTAL=$((TOTAL + SI_OUTPUT_N))
    FAIL=$((FAIL + SI_OUTPUT_N))
    echo "  FAIL: stream I/O tests"
    echo "$SI_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [53] Monotonic timers
echo "[53] Monotonic Timers"
MT_OUTPUT=$(./eigenscript ../tests/test_monotonic_timers.eigs 2>&1); MT_OUTPUT_RC=$?
MT_OUTPUT_N=$(derive_count "$MT_OUTPUT" "[53] Monotonic Timers")
if rc_ok "$MT_OUTPUT_RC" "$MT_OUTPUT" && echo "$MT_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + MT_OUTPUT_N))
    PASS=$((PASS + MT_OUTPUT_N))
    echo "  PASS: all $MT_OUTPUT_N monotonic timer checks"
else
    TOTAL=$((TOTAL + MT_OUTPUT_N))
    FAIL=$((FAIL + MT_OUTPUT_N))
    echo "  FAIL: monotonic timer tests"
    echo "$MT_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [123] Wall clock (clock_unix, #683)
echo "[123] Wall Clock (clock_unix)"
CU_OUTPUT=$(./eigenscript ../tests/test_clock_unix.eigs 2>&1); CU_OUTPUT_RC=$?
CU_OUTPUT_N=$(derive_count "$CU_OUTPUT" "[123] Wall Clock")
if rc_ok "$CU_OUTPUT_RC" "$CU_OUTPUT" && echo "$CU_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + CU_OUTPUT_N))
    PASS=$((PASS + CU_OUTPUT_N))
    echo "  PASS: all $CU_OUTPUT_N clock_unix checks"
else
    TOTAL=$((TOTAL + CU_OUTPUT_N))
    FAIL=$((FAIL + CU_OUTPUT_N))
    echo "  FAIL: clock_unix tests"
    echo "$CU_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

echo "[124] Uncapped Plain Loops Past 1e8 (#772)"
# Pre-#772 the sandbox cap's 100M default arm fired outside any sandbox and
# silently broke the running loop (exit 0, wrong results). ~8s release.
check_eigs_suite "plain loop crosses the old 1e8 default cap uncapped" "test_loop_cap_772.eigs" "cap772: loop crossed 1e8 uncapped PASS"
echo ""

# [55] Concurrency: spawn/join/channel
echo "[55] Concurrency"
CC_OUTPUT=$(./eigenscript ../tests/test_concurrent.eigs 2>&1)
CC_RC=$?
# rc_ok runs in this shell, not inside $(...), so a tolerated leak reaches the
# LEAKED tally; the summary is pinned to the file's six tests (T1-T6, #2322),
# so a run that stops after T1 with "Concurrent: 1 passed, 0 failed" is red.
CC_DONE=no
if rc_ok "$CC_RC" "$CC_OUTPUT" && grep -qxF 'Concurrent: 6 passed, 0 failed' <<< "$CC_OUTPUT"; then CC_DONE=ok; fi
check "Concurrency program completed (status and final summary)" "$CC_DONE" "ok"
CC_PASS=$(echo "$CC_OUTPUT" | grep -c "^PASS:" || true)
CC_FAIL=$(echo "$CC_OUTPUT" | grep -c "^FAIL:" || true)
TOTAL=$((TOTAL + CC_PASS + CC_FAIL))
PASS=$((PASS + CC_PASS))
FAIL=$((FAIL + CC_FAIL))
if [ "$CC_FAIL" -eq 0 ]; then
    echo "  PASS: all concurrency checks"
else
    echo "  FAIL: concurrency tests ($CC_FAIL failed)"
    echo "$CC_OUTPUT" | grep "FAIL:" | head -5
fi
echo ""

# [55a] Mutable values copy across every concurrency transfer (#1148/#1153)
echo "[55a] Concurrency Mutable-Value Copies"
check_eigs_suite "buffer/text-builder copies: channel, nested, join, cooperative task" \
    test_transfer_copy.eigs "PASS: concurrency mutable values copy"
echo ""

# [56] EigenStore embedded database
echo "[56] EigenStore Database"
ST_OUTPUT=$(./eigenscript ../tests/test_store.eigs 2>&1); ST_OUTPUT_RC=$?
STORE_N=$(derive_count "$ST_OUTPUT" "[56] EigenStore")
if rc_ok "$ST_OUTPUT_RC" "$ST_OUTPUT" && echo "$ST_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + STORE_N))
    PASS=$((PASS + STORE_N))
    echo "  PASS: all $STORE_N store checks"
else
    TOTAL=$((TOTAL + STORE_N))
    FAIL=$((FAIL + STORE_N))
    echo "  FAIL: store tests"
    echo "$ST_OUTPUT" | grep -i "FAIL\|assert\|error" | head -5
fi
echo ""

# [58] GC-adjacent value paths and misc coverage gaps
echo "[58] GC & Free Paths"
GC_OUTPUT=$(./eigenscript ../tests/test_gc.eigs 2>&1); GC_OUTPUT_RC=$?
GC_OUTPUT_N=$(derive_count "$GC_OUTPUT" "[58] GC & Free Paths")
if rc_ok "$GC_OUTPUT_RC" "$GC_OUTPUT" && echo "$GC_OUTPUT" | grep -q "All gc tests passed"; then
    TOTAL=$((TOTAL + GC_OUTPUT_N))
    PASS=$((PASS + GC_OUTPUT_N))
    echo "  PASS: all $GC_OUTPUT_N GC/free checks"
else
    TOTAL=$((TOTAL + GC_OUTPUT_N))
    FAIL=$((FAIL + GC_OUTPUT_N))
    echo "  FAIL: GC tests"
    echo "$GC_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [57] Coverage v2 — close gcov gaps in eval/builtins/eigenscript/ext_store
echo "[57] Coverage V2"
CV2_OUTPUT=$(./eigenscript ../tests/test_coverage_v2.eigs 2>&1); CV2_OUTPUT_RC=$?
if rc_ok "$CV2_OUTPUT_RC" "$CV2_OUTPUT" && echo "$CV2_OUTPUT" | grep -q "All coverage-v2 tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all coverage-v2 checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: coverage-v2 tests"
    echo "$CV2_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [54] Example smoke tests
echo "[54] Example Smoke Tests"
EX_OUTPUT=$(CHILD_TALLY=EXAMPLES bash "$TESTS_DIR/test_examples.sh" 2>&1)

# Count passes from output
child_counts EX "$EX_OUTPUT"

TOTAL=$((TOTAL + EX_PASS + EX_FAIL))
PASS=$((PASS + EX_PASS))
FAIL=$((FAIL + EX_FAIL))

echo "$EX_OUTPUT" | grep "EXAMPLES:"
echo ""

# [59] Import error paths (not-found, parse-errors)
echo "[59] Import Error Paths"
IE_OUTPUT=$(./eigenscript ../tests/test_import_errors.eigs 2>&1); IE_OUTPUT_RC=$?
IE_OUTPUT_N=$(derive_count "$IE_OUTPUT" "[59] Import Error Paths")
if rc_ok "$IE_OUTPUT_RC" "$IE_OUTPUT" && echo "$IE_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + IE_OUTPUT_N))
    PASS=$((PASS + IE_OUTPUT_N))
    echo "  PASS: all $IE_OUTPUT_N import-error checks"
else
    TOTAL=$((TOTAL + IE_OUTPUT_N))
    FAIL=$((FAIL + IE_OUTPUT_N))
    echo "  FAIL: import-error tests"
    echo "$IE_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

echo "[59a] import args keeps the CLI-args builtin (#1236)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
if EIGENSCRIPT=./eigenscript bash "$TESTS_DIR/test_args_import.sh" >/dev/null 2>&1; then
    PASS=$((PASS + 1))
    echo "  PASS: args.parse_args under import args (5 fresh-process checks)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: args.parse_args under import args -- run tests/test_args_import.sh"
fi
echo ""

# [61] Hash builtins (SHA-256, MD5, HMAC-SHA256)
echo "[61] Hash Builtins"
HA_OUTPUT=$(./eigenscript ../tests/test_hash.eigs 2>&1); HA_OUTPUT_RC=$?
HA_OUTPUT_N=$(derive_count "$HA_OUTPUT" "[61] Hash")
if rc_ok "$HA_OUTPUT_RC" "$HA_OUTPUT" && echo "$HA_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + HA_OUTPUT_N))
    PASS=$((PASS + HA_OUTPUT_N))
    echo "  PASS: all $HA_OUTPUT_N hash checks"
else
    TOTAL=$((TOTAL + HA_OUTPUT_N))
    FAIL=$((FAIL + HA_OUTPUT_N))
    echo "  FAIL: hash tests"
    echo "$HA_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [63] UI toolkit unit tests (headless, stubs gfx)
echo "[63] UI Toolkit"
UI_OUTPUT=$(./eigenscript ../tests/test_ui.eigs 2>&1); UI_OUTPUT_RC=$?
UI_OUTPUT_N=$(derive_count "$UI_OUTPUT" "[63] UI Toolkit")
if rc_ok "$UI_OUTPUT_RC" "$UI_OUTPUT" && echo "$UI_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + UI_OUTPUT_N))
    PASS=$((PASS + UI_OUTPUT_N))
    echo "  PASS: all $UI_OUTPUT_N UI toolkit checks"
else
    TOTAL=$((TOTAL + UI_OUTPUT_N))
    FAIL=$((FAIL + UI_OUTPUT_N))
    echo "  FAIL: UI toolkit tests"
    echo "$UI_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [62] Audio synthesis builtins (probe-gated — needs gfx build)
AUDIO_PROBE_FILE=$(mktemp /tmp/eigs_audio_probe_XXXXXX.eigs)
cat > "$AUDIO_PROBE_FILE" <<'PROBE'
try:
    s is audio_sine of [440, 0.01, 0.5]
    print of (len of s)
catch problem:
    print of problem.message
PROBE
AUDIO_PROBE_OUT=$(./eigenscript "$AUDIO_PROBE_FILE" 2>&1); AUDIO_PROBE_RC=$?   # try/catch probe, judged (#2322)
rm -f "$AUDIO_PROBE_FILE"

echo "[62] Audio Synthesis"
if ! rc_ok "$AUDIO_PROBE_RC" "$AUDIO_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [62] the capability probe did not run cleanly (rc=$AUDIO_PROBE_RC)"
    printf '%s\n' "$AUDIO_PROBE_OUT" | sed 's/^/      /' | head -10
    echo ""
elif ! echo "$AUDIO_PROBE_OUT" | grep -q "undefined variable"; then
    # #1361 EIGS_STRICT=0: pins the rejected-argument stand-ins audio_sine/audio_mix -> [], audio_play_loop -> 0, audio_stream_push -> 0.
    AU_OUTPUT=$(suite_program_run test_audio.eigs ./eigenscript ../tests/test_audio.eigs 2>&1); AU_OUTPUT_RC=$?
    if rc_ok "$AU_OUTPUT_RC" "$AU_OUTPUT" && echo "$AU_OUTPUT" | grep -q "All tests passed"; then
        TOTAL=$((TOTAL + 1))
        PASS=$((PASS + 1))
        echo "  PASS: all audio checks"
    else
        TOTAL=$((TOTAL + 1))
        FAIL=$((FAIL + 1))
        echo "  FAIL: audio tests"
        echo "$AU_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
    fi
    echo ""
else
    section_skip "binary built without EIGENSCRIPT_EXT_GFX"
    echo ""
fi

# [120] gfx text metrics (#593 — probe-gated: needs a gfx build). Two runs:
# a forced-fallback run (EIGS_GFX_FONT pointing nowhere — the deterministic
# off-switch) must report fallback-mode: 1 and pin the bitmap math exactly;
# the default-env run must pass under EITHER text renderer (the machine may
# or may not have libSDL2_ttf + a system font). Both use the dummy video
# driver for the windowed gfx_text render smoke.
GT_PROBE_FILE=$(mktemp /tmp/eigs_gt_probe_XXXXXX.eigs)
cat > "$GT_PROBE_FILE" <<'PROBE'
try:
    print of (gfx_text_width of ["m", 1])
catch problem:
    print of problem.message
PROBE
GT_PROBE_OUT=$(./eigenscript "$GT_PROBE_FILE" 2>&1); GT_PROBE_RC=$?   # try/catch probe, judged (#2322)
rm -f "$GT_PROBE_FILE"

echo "[120b] Gfx Text Metrics"
if ! rc_ok "$GT_PROBE_RC" "$GT_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [120b] the capability probe did not run cleanly (rc=$GT_PROBE_RC)"
    printf '%s\n' "$GT_PROBE_OUT" | sed 's/^/      /' | head -10
    echo ""
elif ! echo "$GT_PROBE_OUT" | grep -q "undefined variable"; then
    # #1361 EIGS_STRICT=0: pins gfx_text_width of a non-string answering 0 (line 38), in both renderer modes.
    GT_FB=$(suite_program_run test_gfx_text.eigs gfx_headless_run 30 env EIGS_STRICT=0 EIGS_GFX_FONT=/nonexistent/eigs-no-font.ttf ./eigenscript ../tests/test_gfx_text.eigs 2>&1); GT_FB_RC=$?
    GT_DEF=$(suite_program_run test_gfx_text.eigs gfx_headless_run 30 env EIGS_STRICT=0 ./eigenscript ../tests/test_gfx_text.eigs 2>&1); GT_DEF_RC=$?
    if rc_ok "$GT_FB_RC" "$GT_FB" && echo "$GT_FB" | grep -q "All tests passed" \
       && echo "$GT_FB" | grep -q "fallback-mode: 1" \
       && rc_ok "$GT_DEF_RC" "$GT_DEF" && echo "$GT_DEF" | grep -q "All tests passed"; then
        TOTAL=$((TOTAL + 1))
        PASS=$((PASS + 1))
        echo "  PASS: fallback pinned + active-renderer invariants"
    else
        TOTAL=$((TOTAL + 1))
        FAIL=$((FAIL + 1))
        echo "  FAIL: gfx text metrics"
        echo "$GT_FB" | grep -iE "assert|error|FAIL" | head -3
        echo "$GT_DEF" | grep -iE "assert|error|FAIL" | head -3
    fi
    echo ""
else
    section_skip "binary built without EIGENSCRIPT_EXT_GFX"
    echo ""
fi

# [133] gfx argument-type guards (#1007 — probe-gated: needs a gfx build).
# Three *_open builtins read `.data.num` with no type check, so a string
# where a number belonged reinterpreted a char* as a double: gfx_open
# answered 1 for a 0x0 window, audio_open and audio_capture_open answered
# real device ids and took the audio device with them.
#
# With EIGS_STRICT unset, 0 or 1, the guards must raise type_mismatch
# before loading SDL. A missing library therefore still exercises argument
# validation. With a renderer, each pass also reads back pixels after a
# rejected draw to prove the framebuffer was preserved. The matching golden
# transcript pins the assertion counts for the available renderer and audio
# device, including the device-dependent sample checks.
#
# Still NOT covered: leaks on those paths ([137]). The container-shape and
# readback halves live in [99s].
GA_PROBE_FILE=$(mktemp /tmp/eigs_ga_probe_XXXXXX.eigs)
cat > "$GA_PROBE_FILE" <<'PROBE'
try:
    print of (gfx_text_width of ["m", 1])
catch problem:
    print of problem.message
PROBE
GA_PROBE_OUT=$(./eigenscript "$GA_PROBE_FILE" 2>&1); GA_PROBE_RC=$?   # try/catch probe, judged (#2322)
rm -f "$GA_PROBE_FILE"

echo "[133] Gfx Argument-Type Guards"
if ! rc_ok "$GA_PROBE_RC" "$GA_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [133] the capability probe did not run cleanly (rc=$GA_PROBE_RC)"
    printf '%s\n' "$GA_PROBE_OUT" | sed 's/^/      /' | head -10
    echo ""
elif ! echo "$GA_PROBE_OUT" | grep -q "undefined variable"; then
    # One transcript for both hosted variants: the program uses no HTTP
    # builtin, and release and server print the same bytes in every state.
    golden_begin
    GA_PIXEL_N=0; GA_AUDIO_STRICT=0; GA_ALL=
    for GA_MODE in plain default strict; do
        case "$GA_MODE" in plain) GA_ENV=(EIGS_STRICT=0) ;; default) GA_ENV=(-u EIGS_STRICT) ;; strict) GA_ENV=(EIGS_STRICT=1) ;; esac
        suite_program_run test_gfx_argtypes.eigs gfx_headless_run 30 env "${GA_ENV[@]}" SDL_AUDIODRIVER=dummy ./eigenscript ../tests/test_gfx_argtypes.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; GA_RC=$?
        # Two declared capability bits, or a failed SDL load, choose the
        # golden pair: tests/golden/133.{gfx10,gfx11,gfx-nosdl}. All markers
        # and counts remain byte-exact in the transcript.
        GA_BITS=00
        if grep -qxF 'pixel-proof: 1' "$GOLDEN_STEP_OUT"; then GA_BITS=10; GA_PIXEL_N=$((GA_PIXEL_N + 1)); fi
        if grep -qxF 'audio-device: 1' "$GOLDEN_STEP_OUT"; then
            GA_BITS="${GA_BITS%?}1"; [ "$GA_MODE" = strict ] && GA_AUDIO_STRICT=1
        fi
        # A host with no libSDL2 at all (the macOS runners) prints the
        # runtime's load failure on stderr: that is its own expectation, not a
        # line to normalize away. A load failure beside a bit that needs SDL is
        # contradictory; golden_gfx_key refuses the combined value. Bits 00 and
        # 01 without it have no golden files: gfx_open answers 0 only after a
        # stderr diagnostic (src/ext_gfx.c), and past a successful load that
        # names a failing SDL on the host, not an expectation. golden_gfx_key
        # FAILs them quoting that diagnostic, and --bless refuses them.
        if grep -qxF 'gfx_open: cannot load libSDL2' "$GOLDEN_STEP_ERR"; then GA_BITS="nosdl${GA_BITS#00}"; fi
        if [ "$GA_MODE" = plain ]; then
            GA_FIRST_BITS=$GA_BITS
            golden_gfx_key "$GA_BITS" "$(gfx_open_reason "$(<"$GOLDEN_STEP_ERR")")"
        fi
        check "$GA_MODE gfx availability stable across modes" "$GA_BITS" "$GA_FIRST_BITS"
        golden_add "test_gfx_argtypes.eigs $GA_MODE"
        GA_ALL="$GA_ALL$GOLDEN_STEP_TEXT
"
        check_program_status "$GA_MODE gfx argument-type exit status" "$GA_RC" "$GOLDEN_STEP_TEXT"
    done
    # Tape check for audio_capture_open. audio_capture_open is trace-recorded, so a guard
    # placed below TRACE_NONDET_TAKE returns before TRACE_NONDET_RECORD and
    # writes no record on capture — while replay's TAKE still consumes one,
    # shifting every later record for that name and replaying the REJECTED
    # call as a real device id, silently, even under EIGS_STRICT=1. That is
    # exactly what the first version of #1007's fix did, and the argument checks
    # above run without EIGS_TRACE/EIGS_REPLAY.
    # docs/TRACE.md's headline contract is the oracle: capture and replay of
    # the same program must produce identical output.
    GA_TDIR=$(mktemp -d /tmp/eigs_ga_tape_XXXXXX)
    cat > "$GA_TDIR/tape.eigs" <<'TAPEPROG'
try:
    audio_capture_open of ["44100", "1"]
catch e:
    print of e.kind
print of (audio_capture_open of [44100, 1])
print of (audio_capture_close of null)
TAPEPROG
    # The rejected call raises into catch; only the valid call reaches the tape.
    gfx_headless_run 30 env EIGS_STRICT=0 SDL_AUDIODRIVER=dummy EIGS_TRACE="$GA_TDIR/r.tape" ./eigenscript "$GA_TDIR/tape.eigs" > "$GA_TDIR/first.out" 2>&1; GA_RC=$?
    golden_check_run "audio tape capture" "$GA_RC" "$(cat "$GA_TDIR/first.out")"
    gfx_headless_run 30 env EIGS_STRICT=0 SDL_AUDIODRIVER=dummy EIGS_REPLAY="$GA_TDIR/r.tape" ./eigenscript "$GA_TDIR/tape.eigs" > "$GA_TDIR/second.out" 2>&1; GA_RC=$?
    golden_check_run "audio tape replay" "$GA_RC" "$(cat "$GA_TDIR/second.out")"
    if cmp -s "$GA_TDIR/first.out" "$GA_TDIR/second.out"; then GA_TAPE_OK=1; else GA_TAPE_OK=0; fi
    # A rejected call must consume NO record, so a tape of this program holds
    # exactly one — the well-typed call. Pinned rather than merely compared,
    # because two runs that BOTH lost the record would still be identical.
    # `grep -c` prints 0 AND exits 1 when it matches nothing, so a trailing
    # `|| echo 0` appends a SECOND line and the diagnostic reads "0\n0".
    GA_TAPE_N=$(grep -c '^N ' "$GA_TDIR/r.tape" 2>/dev/null); GA_TAPE_N=${GA_TAPE_N:-0}
    rm -rf "$GA_TDIR"

    # The same tape contract applies to gfx_read, whose #1007 guard had
    # to be placed above TRACE_NONDET_TAKE for the identical reason. Its own
    # program, because the record count is pinned BY NAME (`N gfx_read=`) and
    # a shared program would let one builtin's record satisfy the other's pin.
    # Environment-independent: with no renderer the well-typed read still
    # records (a null), so the count is 1 either way — while the pre-guard
    # binary records 2 (measured), which is what makes the row discriminate.
    GA_RDIR=$(mktemp -d /tmp/eigs_ga_read_XXXXXX)
    cat > "$GA_RDIR/tape.eigs" <<'READPROG'
o is gfx_open of [32, 32, "eigs #1007 gfx_read tape"]
ignore is gfx_clear of [1, 2, 3]
try:
    gfx_read of ["1", 1]
catch e:
    print of e.kind
print of (gfx_read of [1, 1])
ignore is gfx_close of null
READPROG
    # The rejected read raises into catch before the well-typed read.
    gfx_headless_run 30 env EIGS_STRICT=0 SDL_AUDIODRIVER=dummy EIGS_TRACE="$GA_RDIR/r.tape" ./eigenscript "$GA_RDIR/tape.eigs" > "$GA_RDIR/first.out" 2>&1; GA_RC=$?
    golden_check_run "gfx_read tape capture" "$GA_RC" "$(cat "$GA_RDIR/first.out")"
    gfx_headless_run 30 env EIGS_STRICT=0 SDL_AUDIODRIVER=dummy EIGS_REPLAY="$GA_RDIR/r.tape" ./eigenscript "$GA_RDIR/tape.eigs" > "$GA_RDIR/second.out" 2>&1; GA_RC=$?
    golden_check_run "gfx_read tape replay" "$GA_RC" "$(cat "$GA_RDIR/second.out")"
    if cmp -s "$GA_RDIR/first.out" "$GA_RDIR/second.out"; then GA_READ_OK=1; else GA_READ_OK=0; fi
    GA_READ_N=$(grep -c '^N [0-9][0-9]* gfx_read=' "$GA_RDIR/r.tape" 2>/dev/null); GA_READ_N=${GA_READ_N:-0}
    rm -rf "$GA_RDIR"

    # Repeat both tape checks with EIGS_STRICT=1 (#1361). As with 0 above,
    # the argument guard raises type_mismatch before recording or consuming
    # an entry. Each program catches the error and makes one valid call.
    GA_DDIR=$(mktemp -d /tmp/eigs_ga_dflt_XXXXXX)
    cat > "$GA_DDIR/cap.eigs" <<'DFLTCAP'
try:
    print of (audio_capture_open of ["44100", "1"])
catch e:
    print of "rejected"
print of (audio_capture_open of [44100, 1])
print of (audio_capture_close of null)
DFLTCAP
    cat > "$GA_DDIR/read.eigs" <<'DFLTREAD'
o is gfx_open of [32, 32, "eigs #1361 strict-mode tape"]
ignore is gfx_clear of [1, 2, 3]
try:
    print of (gfx_read of ["1", 1])
catch e:
    print of "rejected"
print of (gfx_read of [1, 1])
ignore is gfx_close of null
DFLTREAD
    GA_DFLT_OK=1
    for __ga_p in cap read; do
        gfx_headless_run 30 env EIGS_STRICT=1 SDL_AUDIODRIVER=dummy EIGS_TRACE="$GA_DDIR/$__ga_p.tape" ./eigenscript "$GA_DDIR/$__ga_p.eigs" > "$GA_DDIR/$__ga_p.1" 2>&1; GA_RC=$?
        golden_check_run "strict $__ga_p tape capture" "$GA_RC" "$(cat "$GA_DDIR/$__ga_p.1")"
        gfx_headless_run 30 env EIGS_STRICT=1 SDL_AUDIODRIVER=dummy EIGS_REPLAY="$GA_DDIR/$__ga_p.tape" ./eigenscript "$GA_DDIR/$__ga_p.eigs" > "$GA_DDIR/$__ga_p.2" 2>&1; GA_RC=$?
        golden_check_run "strict $__ga_p tape replay" "$GA_RC" "$(cat "$GA_DDIR/$__ga_p.2")"
        cmp -s "$GA_DDIR/$__ga_p.1" "$GA_DDIR/$__ga_p.2" || GA_DFLT_OK=0
        grep -qx rejected "$GA_DDIR/$__ga_p.1" || GA_DFLT_OK=0   # the strict path really raised
    done
    GA_DFLT_CAP_N=$(grep -c '^N [0-9][0-9]* audio_capture_open=' "$GA_DDIR/cap.tape" 2>/dev/null); GA_DFLT_CAP_N=${GA_DFLT_CAP_N:-0}
    GA_DFLT_READ_N=$(grep -c '^N [0-9][0-9]* gfx_read=' "$GA_DDIR/read.tape" 2>/dev/null); GA_DFLT_READ_N=${GA_DFLT_READ_N:-0}
    rm -rf "$GA_DDIR"
    # Intrinsic tape oracles stay live; a transcript cannot replace these
    # comparisons and independently pinned record counts.
    check "audio capture tape roundtrip" "$GA_TAPE_OK:$GA_TAPE_N" "1:1"
    check "gfx_read tape roundtrip" "$GA_READ_OK:$GA_READ_N" "1:1"
    check "strict gfx tape roundtrip and rejection" "$GA_DFLT_OK:$GA_DFLT_CAP_N:$GA_DFLT_READ_N" "1:1:1"
    # #1609: in a lane that owns renderer coverage (gfx_renderer_required,
    # tests/gfx_headless.sh) the pixel proof must run in all three passes, and
    # a missing SDL is a FAIL that names gfx_open's own reason instead of the
    # NOTE below: there a matching gfx-nosdl transcript is not enough. The
    # renderer evidence is its own row, apart from the argument checks the
    # transcript holds.
    if [ "$GA_PIXEL_N" = 3 ]; then
        TOTAL=$((TOTAL + 1)); PASS=$((PASS + 1))
        echo "  PASS: the pixel proof ran on a real SDL renderer in all three passes (rejected draws left the framebuffer unchanged)"
    elif gfx_renderer_required; then
        TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
        echo "  FAIL: [133] needs a real SDL renderer here (EIGS_REQUIRE_GFX_RENDERER=$EIGS_REQUIRE_GFX_RENDERER), but the pixel proof ran in $GA_PIXEL_N of 3 passes: $(gfx_open_reason "$GA_ALL")"
    else
        # Say out loud what this environment could NOT exercise, rather than
        # letting a green line imply full coverage.
        echo "  NOTE: dummy SDL unavailable — rejected-draw framebuffer preservation was not exercised."
    fi
    [ "$GA_AUDIO_STRICT" = 1 ] || echo "  NOTE: no audio device — the live mixer channel checks did not run."
    golden_end
    echo ""
elif gfx_renderer_required; then
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: [133] needs a real SDL renderer here (EIGS_REQUIRE_GFX_RENDERER=$EIGS_REQUIRE_GFX_RENDERER), but the binary was built without EIGENSCRIPT_EXT_GFX"
    echo ""
else
    section_skip "binary built without EIGENSCRIPT_EXT_GFX"
    echo ""
fi

# [134] Pointer-disclosure oracle (#1007 — probe-gated: needs a gfx build).
#
# The sharpest half of #1007 is not a wrong answer, it is an INFORMATION LEAK:
# several ext_gfx builtins BUILD their returned data out of an unchecked
# `.data.num`, so a string argument copied a reinterpreted `char *` into a
# list the script reads back. On the parent binary
# `audio_sweep of ["100", 200, 0.01, 0.5, 0]` returned samples beginning
# 3.62e-314 / 3.44e-314 / 3.71e-314 on three consecutive runs — an ASLR
# pointer, fresh each time.
#
# That per-run freshness IS the detector, and it needs no name list: run each
# probe TWICE and diff. A stable answer is fine whatever it is; a differing
# one means address-space state reached the program. This is why the check is
# here and not in the .eigs file — a program cannot compare itself across two
# processes.
#
# The list was DERIVED this way, not read: writing the fix from the six audio
# generators left `audio_gain` unguarded, and only running the sweep found it.
#
# POSITIVE CONTROL. With every site fixed, "nothing differs" is also what an
# empty probe list, a mistyped path, or a binary that errors on every program
# prints. So the last row is a genuinely nondeterministic expression that MUST
# be reported as differing; if it does not, the detector is blind and the
# section fails regardless of the other rows.
GD_PROBE_FILE=$(mktemp /tmp/eigs_gd_probe_XXXXXX.eigs)
cat > "$GD_PROBE_FILE" <<'PROBE'
try:
    print of (gfx_text_width of ["m", 1])
catch problem:
    print of problem.message
PROBE
GD_PROBE_OUT=$(./eigenscript "$GD_PROBE_FILE" 2>&1); GD_PROBE_RC=$?   # try/catch probe, judged (#2322)
rm -f "$GD_PROBE_FILE"

echo "[134] Pointer-Disclosure Oracle (#1007)"
if ! rc_ok "$GD_PROBE_RC" "$GD_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [134] the capability probe did not run cleanly (rc=$GD_PROBE_RC)"
    printf '%s\n' "$GD_PROBE_OUT" | sed 's/^/      /' | head -10
    echo ""
elif ! echo "$GD_PROBE_OUT" | grep -q "undefined variable"; then
    GD_DIR=$(mktemp -d /tmp/eigs_gd_XXXXXX)
    GD_LEAKS=""; GD_RUN=0; GD_EMPTY=""
    gd_probe() {   # <name> <program> <expect: same|differ>
        local nm="$1" prog="$2" want="$3" a b a_full b_full a_rc b_rc
        case "$nm" in
            audio_mix|random_control) printf '%s\n' "$prog" > "$GD_DIR/p.eigs" ;;
            *) printf 'try:\n    %s\ncatch err:\n    print of err.kind\n' "$prog" > "$GD_DIR/p.eigs" ;;
        esac
        a_full=$(gfx_headless_run 30 env EIGS_STRICT=0 SDL_AUDIODRIVER=dummy ./eigenscript "$GD_DIR/p.eigs" 2>&1); a_rc=$?
        b_full=$(gfx_headless_run 30 env EIGS_STRICT=0 SDL_AUDIODRIVER=dummy ./eigenscript "$GD_DIR/p.eigs" 2>&1); b_rc=$?
        a=${a_full%%$'\n'*}; b=${b_full%%$'\n'*}
        if ! rc_ok "$a_rc" "$a_full" || ! rc_ok "$b_rc" "$b_full" ||
           [ "$a_rc" -ne 0 ] || [ "$b_rc" -ne 0 ]; then
            GD_EMPTY="$GD_EMPTY $nm(exit)"
        fi
        case "$nm" in
            audio_mix|random_control) ;;
            *) if [ "$a" != type_mismatch ] || [ "$b" != type_mismatch ]; then
                   GD_EMPTY="$GD_EMPTY $nm(type)"
               fi ;;
        esac
        GD_RUN=$((GD_RUN + 1))
        # A probe that produced nothing measured nothing — two empty strings
        # compare equal and would score as "no disclosure". Nor is a stable
        # ERROR message a pass: an arity change, a rename or a parse slip
        # degrades the probe into a diagnostic that is identical both runs.
        case "$a" in
            "")                       GD_EMPTY="$GD_EMPTY $nm" ;;
            Error*|*"undefined variable"*|*"Parse error"*) GD_EMPTY="$GD_EMPTY $nm(error)" ;;
        esac
        if [ "$want" = "same" ]; then
            [ "$a" != "$b" ] && GD_LEAKS="$GD_LEAKS $nm"
        else
            [ "$a" = "$b" ] && GD_LEAKS="$GD_LEAKS control:$nm"
        fi
    }
    # EVERY ROW BELOW WAS VERIFIED DISCRIMINATING against a build of the parent
    # commit: each reports DIFFER there and `same` here. That check is the
    # whole point and it is not automatic — two earlier spellings punned an
    # argument that structurally CANNOT leak, so those rows passed against a
    # binary with the guard deleted:
    #
    #   audio_square: punning `freq` makes the phase never advance, so every
    #     sample is +amp exactly and the output is identical run to run. The
    #     disclosing argument is `amplitude`, which is written into the samples.
    #   audio_envelope: `attack`/`decay`/`release` only feed
    #     `(int)(x * rate)`, which casts the denormal to 0 and can never reach
    #     the output. Only `sustain` multiplies samples — and only when the
    #     list is long enough to HAVE a sustain region, hence 32 elements.
    #
    # So: pun the argument that reaches the returned data, and confirm the row
    # fires against a known-bad binary before trusting it.
    gd_probe audio_gain     'print of (audio_gain of [([1.0]), "2.0"])'                        same
    gd_probe audio_sine     'print of (audio_sine of [440, 0.01, "0.5"])'                      same
    gd_probe audio_saw      'print of (audio_saw of [440, 0.01, "0.5"])'                       same
    gd_probe audio_square   'print of (audio_square of [440, 0.01, "0.5"])'                    same
    gd_probe audio_sweep    'print of (audio_sweep of [100, 200, 0.01, "0.5", 0])'             same
    gd_probe audio_noise    'print of (audio_noise of [0.001, "0.5"])'                         same
    gd_probe audio_envelope 'print of (audio_envelope of [([0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5,0.5]), 0.0001, 0.0001, "0.5", 0.0001])' same
    # NEGATIVE rows: checked against the parent and found NOT to disclose —
    # audio_mix type-checks both element reads, gfx_text_width int-casts its
    # scale to 0. They are here so a future edit that starts leaking through
    # them goes red, and they are named as non-discriminating so the row count
    # is not mistaken for seven-plus-two of coverage.
    gd_probe audio_mix      'print of (audio_mix of [([1.0]), ([1.0])])'                       same
    gd_probe gfx_text_width 'print of (gfx_text_width of ["m", "2"])'                          same
    gd_probe random_control 'print of (random of null)'                                       differ
    rm -rf "$GD_DIR"

    TOTAL=$((TOTAL + 1))
    if [ -z "$GD_LEAKS" ] && [ -z "$GD_EMPTY" ] && [ "$GD_RUN" = "10" ]; then
        PASS=$((PASS + 1))
        echo "  PASS: $GD_RUN probes, no per-run value reaches the script; the detector's positive control fired"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: pointer-disclosure oracle"
        [ -n "$GD_LEAKS" ] && echo "    differing across runs (a disclosure, or a dead control):$GD_LEAKS"
        [ -n "$GD_EMPTY" ] && echo "    probe produced no output, so it measured nothing:$GD_EMPTY"
        [ "$GD_RUN" = "10" ] || echo "    ran $GD_RUN probes, expected 10"
    fi
    echo ""
else
    section_skip "binary built without EIGENSCRIPT_EXT_GFX"
    echo ""
fi

# [135] ext_gfx guard-order gate (#1007). Deliberately NOT probe-gated: it
# scans SOURCE, so it runs in every lane including the ones where [133]/[134]
# skip for want of a gfx build. That is the point — the fault it catches is
# invisible on a machine that HAS libSDL2, and the lane that would notice is
# the one that cannot run the other two sections.
echo "[135] ext_gfx guard-order (#1007)"
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/../tools/gfx_guard_order_check.sh"; then
    PASS=$((PASS + 1))
    echo "  PASS: every ARG_GUARD in ext_gfx.c precedes its own SDL load"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: a guard is behind its SDL load, or the scan went vacuous (see above)"
fi
echo ""

# [137] ext_gfx.c under ASan+UBSan+LSan over the gfx corpus (#1007).
#
# `make asan-gfx` shipped in #1018 as a TOOL: no suite section and no
# workflow ran it, so the file every app in the fleet and all lib/ui
# modules draw through was still the least instrumented in the repo. This is
# the gate half. Its triage found one leak and it was OURS — gfx_poll's event
# dict, 584 bytes / 6 allocations, leaked on the two paths that decode
# nothing — so no LeakSanitizer suppression file is shipped: after the fix
# the corpus has nothing to suppress, and a suppression with no leak behind
# it is a waiver for a claim nobody checked.
#
# NOT probe-gated on THIS binary: the child finds or builds its own
# asan-gfx binary (deliberately never by running `make`, which would
# re-point src/eigenscript under the suite and trip the #681 fingerprint
# guard), so the section is live in a release run too. It skips cleanly with
# no ASan toolchain, and needs no libSDL2 — SDL is dlopen'd, so the corpus
# walks every argument and allocation path either way and says so when the
# renderer was absent. A lane that sets EIGS_REQUIRE_GFX_RENDERER fails on
# that absence instead (#1609). Its own positive/negative leak controls run
# BEFORE any corpus verdict is believed.
echo "[137] ext_gfx ASan/LSan corpus (#1007)"
# #2320: [137] runs ONCE per CI run. Its binary is never the lane's own (see
# above), so every Linux container lane compiled the same gcc build and judged
# the same corpus. linux / gcc owns it; another lane sets EIGS_GFX137_DEFER to
# its lane id and gets a counted skip naming the owner -- but only for an id on
# the reviewed allowlist (tests/gfx137_defer_allowlist.txt). Any other id is a
# FAIL, never a skip. tests/test_gfx137_once_2320.sh checks ci.yml leaves
# exactly one runner in the queue; the owner's job checks the receipt below.
if [ -n "${EIGS_GFX137_DEFER:-}" ]; then
    AG_DEFER=$(bash "$TESTS_DIR/../tools/gfx137_once.sh" defer "$EIGS_GFX137_DEFER" 2>&1); AG_DEFER_RC=$?
    if [ "$AG_DEFER_RC" = "0" ]; then
        section_skip "$AG_DEFER"
        echo "  GFX137: deferred lane=$EIGS_GFX137_DEFER"
    else
        TOTAL=$((TOTAL + 1))
        FAIL=$((FAIL + 1))
        echo "  FAIL: EIGS_GFX137_DEFER='$EIGS_GFX137_DEFER' may not skip [137] (rc=$AG_DEFER_RC)"
        printf '%s\n' "$AG_DEFER" | sed 's/^/    /'
    fi
else
    # Exercise the corpus with a caller's DISPLAY even on headless CI (#2678).
    AG_OUTPUT=$(DISPLAY=:4242 bash "$TESTS_DIR/test_asan_gfx.sh" 2>&1); AG_RC=$?
    AG_PASSED=$(echo "$AG_OUTPUT" | sed -n 's/^ASan gfx: \([0-9]*\) passed.*/\1/p' | tail -1)
    AG_FAILED=$(echo "$AG_OUTPUT" | sed -n 's/^ASan gfx: [0-9]* passed, \([0-9]*\) failed.*/\1/p' | tail -1)
    TOTAL=$((TOTAL + 1))
    if [ "$AG_RC" = "0" ] && [ "${AG_FAILED:-1}" = "0" ]; then
        if echo "$AG_OUTPUT" | grep -q "(skipped)"; then
            # Round 6 printed this as `PASS: SKIP: ...` and banked the assertion.
            TOTAL=$((TOTAL - 1))
            ag_skip_line=$(echo "$AG_OUTPUT" | grep -m1 'SKIP:' | sed 's/^ *//')
            section_skip "$ag_skip_line"
        elif gfx_renderer_required \
             && ! grep -qxF '  PASS: SDL2 real renderer opened under ASan' <<< "$AG_OUTPUT"; then
            # #1609: a lane that owns renderer coverage needs the corpus to have
            # rendered, not only walked the argument paths. No receipt: the
            # owner's receipt step then fails too.
            FAIL=$((FAIL + 1))
            ag_reason=$(sed -n 's/^  NOTE: no SDL2 renderer coverage — \(.*\); the corpus exercised.*/\1/p' <<< "$AG_OUTPUT")
            echo "  FAIL: [137] needs a real SDL renderer here (EIGS_REQUIRE_GFX_RENDERER=$EIGS_REQUIRE_GFX_RENDERER), but the ASan corpus ran without one: ${ag_reason:-test_asan_gfx.sh reported no opened renderer}"
        else
            PASS=$((PASS + 1))
            echo "  PASS: ext_gfx.c is leak- and UB-clean over the gfx corpus" \
                 "(${AG_PASSED:-?} checks, controls included)"
            # #2320: the owner lane's receipt (tools/gfx137_once.sh receipt).
            echo "  GFX137: ran"
            # #1609: the renderer evidence, on its own line.
            grep -m1 -xF '  PASS: SDL2 real renderer opened under ASan' <<< "$AG_OUTPUT" || true
            echo "$AG_OUTPUT" | grep -m1 "NOTE:" || true
            # #1916: the controls' process-start timing, printed on every pass so
            # each CI host (macOS included) records the distribution its budget
            # is sized from.
            echo "$AG_OUTPUT" | grep -m1 "gfx-timeout controls: completion wall" | sed 's/^/  /' || true
        fi
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: a leak or sanitizer error in the gfx corpus, or the gate's own"
        echo "        leak controls did not fire"
        echo "$AG_OUTPUT" | grep -E "FAIL:|SUMMARY|runtime error:" | head -8 | sed 's/^/    /'
    fi
fi
echo ""

# [132] UI containment render-decode oracle (#823/#859 — probe-gated:
# needs a gfx build). The stubbed [63] suite proves containment and the
# overlay z-order on RECORDED clip/draw state; this section proves them on
# real pixels: the actual SDL software renderer (dummy video driver) draws
# an escaping canvas on_paint, an overflowing label, an open dropdown list
# over a later sibling and past its panel's edge, and a grid whose
# row-label gutter is inside its rect — and gfx_read decodes the back
# buffer. Includes its own planted faults (the registry clip opt-out, and
# re-registering the pre-#859 in-tree list render, must turn the probes
# red).
UC_PROBE_FILE=$(mktemp /tmp/eigs_uc_probe_XXXXXX.eigs)
cat > "$UC_PROBE_FILE" <<'PROBE'
try:
    print of (gfx_text_width of ["m", 1])
catch problem:
    print of problem.message
PROBE
UC_PROBE_OUT=$(./eigenscript "$UC_PROBE_FILE" 2>&1); UC_PROBE_RC=$?   # try/catch probe, judged (#2322)
rm -f "$UC_PROBE_FILE"

echo "[132] UI Containment Render-Decode Oracle"
if ! rc_ok "$UC_PROBE_RC" "$UC_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [132] the capability probe did not run cleanly (rc=$UC_PROBE_RC)"
    printf '%s\n' "$UC_PROBE_OUT" | sed 's/^/      /' | head -10
    echo ""
elif ! echo "$UC_PROBE_OUT" | grep -q "undefined variable"; then
    UC_OUTPUT=$(suite_program_run test_ui_containment_gfx.eigs gfx_headless_run 30 ./eigenscript ../tests/test_ui_containment_gfx.eigs 2>&1); UC_RC=$?
    UC_N=$(derive_count "$UC_OUTPUT" "[132] UI Containment Render-Decode Oracle")
    # #1609: the declared population. The file's one gate is gfx_open; once
    # the window opens every assertion runs, so a run that renders reports
    # exactly this many, and fewer means rows went missing.
    UC_WANT=27
    # #2705: rc_ok decides ONCE and both the PASS and the SKIP branch require
    # it. A `SKIP:` line printed beside a crash or a sanitizer report is not a
    # skip; it used to be counted as one (the [132a] pattern).
    if rc_ok "$UC_RC" "$UC_OUTPUT"; then UC_CLEAN=1; else UC_CLEAN=0; fi
    if [ "$UC_CLEAN" = 1 ] && echo "$UC_OUTPUT" | grep -q "All tests passed" \
       && [ "$UC_N" = "$UC_WANT" ]; then
        TOTAL=$((TOTAL + UC_N))
        PASS=$((PASS + UC_N))
        echo "  PASS: real-pixel containment + overlay z-order + planted faults ($UC_N checks)"
    elif [ "$UC_CLEAN" = 1 ] && echo "$UC_OUTPUT" | grep -q "^SKIP:"; then
        uc_skip_line=$(echo "$UC_OUTPUT" | grep "^SKIP:" | head -1)
        if gfx_renderer_required; then
            # #1609: a lane that owns renderer coverage may not skip here.
            TOTAL=$((TOTAL + 1))
            FAIL=$((FAIL + 1))
            echo "  FAIL: [132] needs a real SDL renderer here (EIGS_REQUIRE_GFX_RENDERER=$EIGS_REQUIRE_GFX_RENDERER), but the oracle skipped ($uc_skip_line): $(gfx_open_reason "$UC_OUTPUT")"
        else
            section_skip "$uc_skip_line"
        fi
    else
        # A run that printed "Tests: 0" still fails one row: FAIL+=0 would let
        # a refused run (a SKIP: beside a sanitizer report) pass.
        uc_fail=$UC_N; [ "$uc_fail" -gt 0 ] 2>/dev/null || uc_fail=1
        TOTAL=$((TOTAL + uc_fail))
        FAIL=$((FAIL + uc_fail))
        if [ "$UC_CLEAN" = 1 ]; then uc_why="$UC_N checks ran, $UC_WANT declared"
        else uc_why="$UC_N checks ran; rc_ok refused the run (rc=$UC_RC, or a sanitizer report), so a SKIP: in it is not a skip"; fi
        echo "  FAIL: ui containment oracle ($uc_why)"
        echo "$UC_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
    fi
    echo ""
elif gfx_renderer_required; then
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: [132] needs a real SDL renderer here (EIGS_REQUIRE_GFX_RENDERER=$EIGS_REQUIRE_GFX_RENDERER), but the binary was built without EIGENSCRIPT_EXT_GFX"
    echo ""
else
    section_skip "binary built without EIGENSCRIPT_EXT_GFX"
    echo ""
fi

# [64] list_truncate builtin
echo "[64] List Truncate"
LT_OUTPUT=$(./eigenscript ../tests/test_list_truncate.eigs 2>&1); LT_OUTPUT_RC=$?
if rc_ok "$LT_OUTPUT_RC" "$LT_OUTPUT" && echo "$LT_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all list_truncate checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: list_truncate tests"
    echo "$LT_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [66] list_remove_at builtin
echo "[66] List Remove At"
LRA_OUTPUT=$(./eigenscript ../tests/test_list_remove_at.eigs 2>&1); LRA_OUTPUT_RC=$?
if rc_ok "$LRA_OUTPUT_RC" "$LRA_OUTPUT" && echo "$LRA_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all list_remove_at checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: list_remove_at tests"
    echo "$LRA_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [121] list_insert_at builtin
echo "[121] List Insert At"
LIA_OUTPUT=$(./eigenscript ../tests/test_list_insert_at.eigs 2>&1); LIA_OUTPUT_RC=$?
if rc_ok "$LIA_OUTPUT_RC" "$LIA_OUTPUT" && echo "$LIA_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all list_insert_at checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: list_insert_at tests"
    echo "$LIA_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [122] list_slice builtin
echo "[122] List Slice"
LSL_OUTPUT=$(./eigenscript ../tests/test_list_slice.eigs 2>&1); LSL_OUTPUT_RC=$?
if rc_ok "$LSL_OUTPUT_RC" "$LSL_OUTPUT" && echo "$LSL_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all list_slice checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: list_slice tests"
    echo "$LSL_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [543] list_index_of builtin
echo "[543] List Index Of"
LIO_OUTPUT=$(./eigenscript ../tests/test_list_index_of.eigs 2>&1); LIO_OUTPUT_RC=$?
if rc_ok "$LIO_OUTPUT_RC" "$LIO_OUTPUT" && echo "$LIO_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all list_index_of checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: list_index_of tests"
    echo "$LIO_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [543] list_contains builtin
echo "[543b] List Contains"
LCO_OUTPUT=$(./eigenscript ../tests/test_list_contains.eigs 2>&1); LCO_OUTPUT_RC=$?
if rc_ok "$LCO_OUTPUT_RC" "$LCO_OUTPUT" && echo "$LCO_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all list_contains checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: list_contains tests"
    echo "$LCO_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""
# [124b] Raw DEFLATE inflate (#684). The surviving name is registered in all
# builds; release uses a catchable no-zlib stub and `make zlib` runs vectors.
ZLIB_PROBE_FILE=$(mktemp /tmp/eigs_zlib_probe_XXXXXX.eigs)
printf '%s\n' 'inflate of [0]' > "$ZLIB_PROBE_FILE"
ZLIB_PROBE_OUT=$(./eigenscript "$ZLIB_PROBE_FILE" 2>&1); ZLIB_PROBE_RC=$?
rm -f "$ZLIB_PROBE_FILE"
echo "[124b] Raw DEFLATE Inflate (#684)"
TOTAL=$((TOTAL + 1))
if echo "$ZLIB_PROBE_OUT" | grep -q "inflate: compiled without zlib support"; then
    PASS=$((PASS + 1))
    echo "  PASS: inflate stub raises 'compiled without zlib support'"
else
    INF_OUTPUT=$(./eigenscript ../tests/test_inflate.eigs 2>&1); INF_OUTPUT_RC=$?
    if rc_ok "$INF_OUTPUT_RC" "$INF_OUTPUT" && echo "$INF_OUTPUT" | grep -q "INFLATE_ALL_PASS"; then
        PASS=$((PASS + 1))
        echo "  PASS: all inflate checks"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: inflate tests (probe rc=$ZLIB_PROBE_RC)"
        echo "$INF_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
    fi
fi
echo ""

# [125] ext_net TCP sockets on the trace tape (#414) — probe-gated like
# [44] HTTP: the server profiles enable net_*; the hosted release binds
# unavailable stubs so direct calls explain which profile is needed.
# Two parts: the loopback echo suite, then the definition-of-done —
# the same file recorded under EIGS_TRACE must replay byte-identically
# under EIGS_REPLAY (the tape pins every socket outcome; the replay run
# performs zero socket syscalls). The N-record count is pinned: an
# unexplained change in tape accounting is a regression, not noise.
NET_PROBE_FILE=$(mktemp /tmp/eigs_net_probe_XXXXXX.eigs)
cat > "$NET_PROBE_FILE" <<'PROBE'
try:
    print of (net_close of -1)
catch problem:
    print of problem.message
PROBE
NET_PROBE_OUT=$(./eigenscript "$NET_PROBE_FILE" 2>&1); NET_PROBE_RC=$?   # try/catch probe, judged (#2322)
rm -f "$NET_PROBE_FILE"

echo "[125] Network Extension (#414)"
if ! rc_ok "$NET_PROBE_RC" "$NET_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [125] the capability probe did not run cleanly (rc=$NET_PROBE_RC)"
    printf '%s\n' "$NET_PROBE_OUT" | sed 's/^/      /' | head -10
    echo ""
elif ! echo "$NET_PROBE_OUT" | grep -Eq "undefined variable|capability unavailable"; then
    NET_OUTPUT=$(./eigenscript ../tests/test_net.eigs 2>&1); NET_OUTPUT_RC=$?
    if rc_ok "$NET_OUTPUT_RC" "$NET_OUTPUT" && echo "$NET_OUTPUT" | grep -q "All net tests passed"; then
        TOTAL=$((TOTAL + 1))
        PASS=$((PASS + 1))
        echo "  PASS: all net builtin checks"
    else
        TOTAL=$((TOTAL + 1))
        FAIL=$((FAIL + 1))
        echo "  FAIL: net builtin tests"
        echo "$NET_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
    fi
    NET_TAPE=$(mktemp /tmp/eigs_net_tape_XXXXXX)
    NET_REC=$(EIGS_TRACE=$NET_TAPE ./eigenscript ../tests/test_net.eigs 2>&1); NET_REC_RC=$?
    NET_REP=$(EIGS_REPLAY=$NET_TAPE ./eigenscript ../tests/test_net.eigs 2>&1); NET_REP_RC=$?
    NET_NREC=$(grep -c '^N [0-9][0-9]* net_' "$NET_TAPE")
    rm -f "$NET_TAPE"
    TOTAL=$((TOTAL + 1))
    if [ "$NET_REC_RC" = "0" ] && echo "$NET_REC" | grep -q "All net tests passed"; then
        PASS=$((PASS + 1))
        echo "  PASS: records under EIGS_TRACE"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: record run broke (rc=$NET_REC_RC)"
    fi
    TOTAL=$((TOTAL + 1))
    if [ "$NET_REP_RC" = "0" ] && [ "$NET_REP" = "$NET_REC" ]; then
        PASS=$((PASS + 1))
        echo "  PASS: replay is byte-identical with no network"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: replay diverged from record (rc=$NET_REP_RC)"
        diff <(printf '%s\n' "$NET_REC") <(printf '%s\n' "$NET_REP") | head -5
    fi
    TOTAL=$((TOTAL + 1))
    if [ "$NET_NREC" = "17" ]; then
        PASS=$((PASS + 1))
        echo "  PASS: tape carries the pinned 17 net N records"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: tape N-record count $NET_NREC != 17 (accounting drift)"
    fi
    echo ""
else
    section_skip "binary built without network support"
fi

# [65] sort_by builtin
echo "[65] Sort By"
SBY_OUTPUT=$(./eigenscript ../tests/test_sort_by.eigs 2>&1); SBY_OUTPUT_RC=$?
if rc_ok "$SBY_OUTPUT_RC" "$SBY_OUTPUT" && echo "$SBY_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all sort_by checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: sort_by tests"
    echo "$SBY_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [67] Index-after-call regression (gap #2: use-after-free in OP_INDEX_GET fast path)
echo "[67] Index After Call"
IAC_OUTPUT=$(./eigenscript ../tests/test_index_after_call.eigs 2>&1); IAC_OUTPUT_RC=$?
IAC_OUTPUT_N=$(derive_count "$IAC_OUTPUT" "[67] Index After Call")
if rc_ok "$IAC_OUTPUT_RC" "$IAC_OUTPUT" && echo "$IAC_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + IAC_OUTPUT_N))
    PASS=$((PASS + IAC_OUTPUT_N))
    echo "  PASS: all $IAC_OUTPUT_N index-after-call checks"
else
    TOTAL=$((TOTAL + IAC_OUTPUT_N))
    FAIL=$((FAIL + IAC_OUTPUT_N))
    echo "  FAIL: index-after-call tests"
    echo "$IAC_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [68] OP_DISPATCH key handling (boxed-num regression + float-discipline)
# + #353 fast-path/builtin error parity (non-list table, non-callable slot)
# + #459 paren-form/opcode agreement pin
echo "[68] Dispatch"
DISP_OUTPUT=$(./eigenscript ../tests/test_dispatch.eigs 2>&1); DISP_OUTPUT_RC=$?
DISP_OUTPUT_N=$(derive_count "$DISP_OUTPUT" "[68] Dispatch")
if rc_ok "$DISP_OUTPUT_RC" "$DISP_OUTPUT" && echo "$DISP_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + DISP_OUTPUT_N))
    PASS=$((PASS + DISP_OUTPUT_N))
    echo "  PASS: all $DISP_OUTPUT_N dispatch checks"
else
    TOTAL=$((TOTAL + DISP_OUTPUT_N))
    FAIL=$((FAIL + DISP_OUTPUT_N))
    echo "  FAIL: dispatch tests"
    echo "$DISP_OUTPUT" | grep -iE "assert|error|FAIL" | head -5
fi
echo ""

# [68b] #459: a user-rebound `dispatch` wins over the OP_DISPATCH
# superinstruction — module-scope rebinds, fn-body write-through rebinds
# (the unit scan descends into function bodies), and the eval escape.
check_eigs_suite "dispatch rebind (module scope + paren form)" test_dispatch_rebind.eigs "All tests passed"
check_eigs_suite "dispatch rebind (fn-body write-through)" test_dispatch_rebind_fn.eigs "All tests passed"
check_eigs_suite "dispatch rebind (eval escape)" test_dispatch_rebind_eval.eigs "All tests passed"

# [70] Temporal interrogatives (prev of, at, state_at). Deep loop histories
# must still answer early-line queries correctly after #827's pruning.
echo "[70] Temporal Interrogatives"
TT_OUTPUT=$(./eigenscript ../tests/test_temporal.eigs 2>&1); TT_OUTPUT_RC=$?
if rc_ok "$TT_OUTPUT_RC" "$TT_OUTPUT" && echo "$TT_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all temporal checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: temporal interrogative tests"
    echo "$TT_OUTPUT" | grep -iE "FAIL|error" | head -5
fi
echo ""

# [70a] #1382 — statement ownership is visible in the tape's L trajectory.
# Covers if/loop/for/return keyword lines, the absence of a synthetic EOF
# stamp, and first-line re-stamping after multi-line index/field/destructure
# values. The live `at` query also proves a pre-for line has no binder value.
TLS_OUTPUT=$(bash ../tests/test_temporal_line_stamps.sh ./eigenscript 2>&1); TLS_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$TLS_RC" "$TLS_OUTPUT" && grep -q "All tests passed" <<< "$TLS_OUTPUT"; then
    PASS=$((PASS + 1)); echo "  PASS: temporal statement/store line stamps (#1382)"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: temporal statement/store line stamps (#1382, rc=$TLS_RC)"
    printf '%s\n' "$TLS_OUTPUT" | sed 's/^/      /'
fi

# [70b] prev-of operand must be a bare name (#634). 'prev of' looks back
# through a variable's assignment history, so a non-name operand (a literal,
# a parenthesised expression, an index/dot) has no trajectory. It used to
# return null silently; now it is a clean parse error, and the program does
# not run. (The precedence half — `prev of x + 1` = `(prev of x) + 1` — is
# asserted in test_soft_keyword_idents.eigs SK19.)
echo "[70b] prev-of requires a variable name (#634)"
PRV_FILE=$(mktemp /tmp/eigs_prev634_XXXX.eigs)
printf 'x is 5\nx is 9\nr is prev of (x + 1)\nprint of "should-not-run"\n' > "$PRV_FILE"
PRV_OUT=$(./eigenscript "$PRV_FILE" </dev/null 2>&1); PRV_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$PRV_RC" -ne 0 ] \
   && echo "$PRV_OUT" | grep -q "requires a variable name" \
   && ! echo "$PRV_OUT" | grep -q "should-not-run"; then
    PASS=$((PASS + 1))
    echo "  PASS: prev of a non-name is a parse error, program does not run"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: prev-of non-name (rc=$PRV_RC)"
    echo "$PRV_OUT" | head -3
fi
rm -f "$PRV_FILE"

# Temporal correctness under JIT/OSR: a deep loop's `at`/`state_at` must not
# freeze at the OSR point (OP_LINE must stamp g_trace_current_line in the JIT).
check_eigs_suite "JIT temporal at/state_at under OSR (g_trace_current_line)" test_jit_temporal_osr.eigs "All tests passed"

# [70c] #827 — the assignment history is reachability-pruned, so an entry no
# backward query can reach is dropped at append time. These pin the four cases
# a naive prune silently breaks: the backward-line-jump counterexample (`at L`
# is a TEMPORAL walk, not "greatest line <= L"), `prev of x at L` when the
# execution-order predecessor was pruned, `when is x at L` counting pruned
# assignments, and alternating lines (which a same-line-run collapse misses).
# These answers are UNCHANGED by #827 — the file passes on the pre-fix binary
# too. It is the semantic half; the memory half is [70d].
check_eigs_suite "temporal history pruning keeps every answer (#827)" test_temporal_pruning.eigs "All tests passed"

# [70g] #868 — occurrence-addressed history. The #827 pruning above keeps only
# the strict suffix minima of the line sequence, so a loop body that assigns one
# name N times retains exactly ONE entry: `what is x at <body line>` answers the
# LAST iteration and every earlier one is unreachable. `<kw> is x when <N>`
# addresses the Nth recorded assignment instead, which is injective and
# edit-stable. Deliberately NOT line-number sensitive, unlike [70]/[70f].
check_eigs_suite "occurrence-addressed temporal history (#868)" test_temporal_when.eigs "All tests passed"

# [70h] #1063 — an interrogated PARAMETER is a slot, binder and history
# included. Its `for` binder stays on the frame slot (the body read the
# incoming argument twice before), slot names are interned at chunk build so
# SET_LOCAL's history key is the one `prev of` presents, and the JIT's
# SET_LOCAL takes the traced helper when history is armed (the tape froze at
# the OSR threshold before). Every parameter row is checked against its
# `local` twin, including two 200k-iteration OSR rows and a spawned worker.
# Line-number sensitive ONLY in the two `what is ... at` checks.
check_eigs_suite "interrogated parameter = slot: binder, history, JIT (#1063)" test_temporal_param.eigs "All tests passed"
# [70i] #1074 — a `for` binder on the loop-env path (interrogated, or shadowing
# a module/outer name) is written by its body into the SAME loop env it lives
# in (OP_SET_NAME_LOCAL), so the body's next read sees the write; before, the
# write went to the function env by name and `p is p + 10; print of p` printed
# the binder (7 8) while the post-loop read printed 18. Binder stays loop-scoped.
check_eigs_suite "for binder in a loop env: body write lands in the loop env (#1074)" test_for_binder_loopenv_write.eigs "All tests passed"
# [70j] #1064 — a for binder that reuses an existing frame slot (parameter,
# `local`, earlier assignment) is restored to its pre-loop value at loop exit
# (exhausted and break paths), so the contract's "does not leak" holds inside
# functions too. A binder with no prior binding is loop-scoped as well since
# #1105 (next block).
check_eigs_suite "for binder over an existing slot is restored after the loop (#1064)" test_for_binder_scoped_in_function.eigs "All tests passed"
# [70j1] #1384 -- the hidden save and restore used by that slot path are
# compiler bookkeeping: neither is an assignment-history/tape event. This
# also keeps temporal answers equal to module scope's loop-env tier.
echo "[70j1] For-binder internal stores stay off history/tape (#1384)"
TOTAL=$((TOTAL + 1))
FBI_OUTPUT=$(CHILD_TALLY=RESULTS bash "$TESTS_DIR/test_for_binder_internal_store.sh" 2>&1); FBI_RC=$?
child_counts FBI "$FBI_OUTPUT"
if child_plan_ok "$FBI_OUTPUT" "$FBI_RC" "^(  )?PASS:" "^(  )?FAIL:"; then
    PASS=$((PASS + 1)); echo "  PASS: all $FBI_PASS internal-store checks"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: for-binder internal stores (rc=$FBI_RC, $FBI_PASS passed, $FBI_FAIL failed)"
    echo "$FBI_OUTPUT" | tail -20 | sed 's/^/    /'
fi
# [70j2] #1105 -- a `for` binder with NO prior binding is loop-scoped inside a
# function exactly as at module scope: the env-skip fast path's fresh frame
# slot is retired at the loop exit, so a post-loop read raises
# `undefined variable` (it returned the last element). Run on both tiers: the
# hot for-range loop is JIT-compiled, and the post-loop read must be loud
# whether or not the loop body went native.
check_eigs_suite "fresh for binder is loop-scoped in a function too (#1105)" test_for_binder_fresh_loop_scoped.eigs "All tests passed"
EIGS_JIT_OFF=1 check_eigs_suite "fresh for binder is loop-scoped in a function too, interpreter tier (#1105)" test_for_binder_fresh_loop_scoped.eigs "All tests passed"
# [70k] #1062 — a module-scope `for` whose body reads the observer stays on the
# CLEAR tier (the overwrite tier skipped the per-iteration reset of the binder's
# observer slot, so `observe of i` accumulated across iterations for a
# pre-bound name and reset for a fresh one -- an optimisation tier observable).
check_eigs_suite "for binder observer history is per iteration on every tier (#1062)" test_for_binder_observer_tier.eigs "All tests passed"

# [70i] #1075 -- an interrogate operand inside a list comprehension arms the
# name like any other expression (the scan's LISTCOMP case was a no-op).
check_eigs_suite "interrogatives inside a comprehension arm the name (#1075)" test_listcomp_interrogate.eigs "All tests passed"

# [70d] #827 — and the history must stay BOUNDED. Peak RSS at two iteration
# counts 8x apart, ceiling + flatness, for a dead-code `prev of`, a live
# `prev of`, and a live `at` query. Pre-fix this ran 203 MB and climbing; it
# froze a 4 GB box. Not a leak — every byte was reachable and freed at exit,
# so no sanitizer sees it. The RSS half may decline only for a key listed in
# tests/temporal_memory_skip_allowlist.txt (macOS, sanitizer builds), and that
# skip is counted here; any other skip FAILS in the child (hq#58). The four
# #868 window checks run on every build.
echo "[70d] Temporal history is bounded (#827)"
TMEM_OUTPUT=$(bash "$TESTS_DIR/test_temporal_memory.sh" 2>&1); TMEM_RC=$?
echo "$TMEM_OUTPUT" | grep -E "^  (PASS|FAIL|baseline|dead|live|at_live|when_live)"
TMEM_N=$(echo "$TMEM_OUTPUT" | sed -n 's/^TEMPORAL_MEM: \([0-9]*\) passed.*/\1/p')
TMEM_F=$(echo "$TMEM_OUTPUT" | sed -n 's/^TEMPORAL_MEM: [0-9]* passed, \([0-9]*\) failed.*/\1/p')
TMEM_S=$(echo "$TMEM_OUTPUT" | sed -n 's/^TEMPORAL_MEM: [0-9]* passed, [0-9]* failed, \([0-9]*\) skipped$/\1/p')
TMEM_N=${TMEM_N:-0}; TMEM_F=${TMEM_F:-0}; TMEM_S=${TMEM_S:-0}
TOTAL=$((TOTAL + TMEM_N + TMEM_F))
PASS=$((PASS + TMEM_N))
FAIL=$((FAIL + TMEM_F))
if [ "$TMEM_S" -gt 0 ]; then
    tmem_skip_line=$(echo "$TMEM_OUTPUT" | grep -m1 "^  SKIP:")
    section_skip "$tmem_skip_line"
fi
if [ "$TMEM_RC" -ne 0 ]; then
    echo "  FAIL: temporal history memory gate (rc=$TMEM_RC)"
fi
echo ""

# [98] Cross-thread channel dict-key survival (#293).
echo "[98] Cross-thread Channel Dict Keys"
XCD_OUTPUT=$(./eigenscript ../tests/test_chan_dict_xthread.eigs 2>&1); XCD_OUTPUT_RC=$?
if rc_ok "$XCD_OUTPUT_RC" "$XCD_OUTPUT" && echo "$XCD_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all cross-thread dict-key checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: cross-thread dict-key tests"
    echo "$XCD_OUTPUT" | grep -iE "MISMATCH|FAIL|error" | head -5
fi
echo ""

# [99] Value-signal observer channel — report_value (#294). Pins agreement
# with report on numeric trajectories: sustained oscillation does not settle,
# fast alternation oscillates, geometric decay converges, and monotone climb
# is neither oscillating nor converged.
echo "[99] Value-Signal Observer (report_value, #294)"
check_eigs_suite "report_value value-channel verdicts" test_observer_value_signal.eigs "All tests passed."

# [99a] Entropy level set (#862). entropy_of_num is H2(1/(1+|x|)), so
# H(x) = H(1/x) = H(-x) identically and every value's level set is
# {x, -x, 1/x, -1/x}. A trajectory confined to it has dH EXACTLY 0 — the
# entropy channel cannot see it at all, by construction, permanently (the
# entropy constants are load-bearing). What makes such programs classify
# correctly is the #294 value channel plus the #861/#892 numeric routing.
# Pins both halves on the exact level set: the value-channel surfaces see a
# sign-flip and a reciprocal oscillator, the named entropy channel still does
# not, and the two disagree. Distinct from [99]: that test's oscillator sits in
# a FLAT-entropy region (dH small, not zero), so it retains its oscillation
# verdict if numerics are re-routed to entropy — verified by planting exactly
# that regression (obs_route_num -> 0), which leaves [99]'s oscillation cases
# green and takes this section to six failures.
echo "[99a] Observer Entropy Level Set (#862)"
check_eigs_suite "sign-flip + reciprocal oscillators on the exact level set" test_observer_level_set.eigs "All tests passed."

# [99u] Observer gate (#915). The gate lets a program skip observer bookkeeping
# (88% of runtime / 8.50x ceiling on a consumer that never interrogates). Its
# failure mode is SILENT-WRONG — a misgated program still runs and still prints,
# with a dead observer channel and nothing to fail on — so this section checks
# the gate DECISION itself, not merely that programs still produce output.
echo "[99u] Observer Gate (#915)"
OBS_GATE_TMP=$(mktemp -d)
# Pin this section's assertion count (mechanical-gates §37). Every mechanism
# below can be deleted one at a time with the suite still green unless the
# CONSUMER counts them: a gate that silently measures LESS still prints OK.
# Bump this deliberately when adding a check, never to make a run pass.
OBS_GATE_TOTAL_BEFORE=$TOTAL
OBS_GATE_SKIPPED_BEFORE=$SKIPPED
OBS_GATE_EXPECTED_CHECKS=49
# 1. Sync gate: the rule "which opcodes read observer state" lives in TWO homes
#    — the /*obs:READS*/ markers in src/vm.h (authoritative, #1024) and the
#    `case OP_...:` arms of chunk_reads_observer() (the consumer). A marker-
#    declared reader missing from the switch means a program using only that
#    opcode gates itself off and then reads slots nobody updated — silent, and
#    forever. This replaces tools/observer_reader_ops_check.py, which derived
#    the reader set from the C SOURCE: that is the open level, where a read can
#    be spelled arbitrarily many ways and no matcher bounds the population
#    (#972 recorded five failed derivations there). The enum is the closed
#    level. Validated by a 5-mutation train; see the tool's header.
TOTAL=$((TOTAL + 1))
if OBS_SYNC_OUT=$("$TESTS_DIR/../tools/obs_reader_sync_check.sh" 2>&1); then
    PASS=$((PASS + 1)); echo "  PASS: ${OBS_SYNC_OUT##*RESULT: PASS — }"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: the observer-reader rule has diverged between src/vm.h and src/chunk.c"
    echo "$OBS_SYNC_OUT" | sed 's/^/    /'
fi
# Answer helper (round 12): an ANSWER-shaped verdict is rc-blind if captured
# with a bare `| head -1` / `| tail -1` — a program that prints the right
# answer and THEN crashes scores PASS. This is the THIRD entry of the same
# class (round 10: closed-verdicts; round 11: measure.sh DONE-then-SIGSEGV;
# round 12: check 40, written in the SAME COMMIT as the measure fix), and
# .claude/rules/test-suite.md names it as the standing rc_ok rule. So the
# class gets a helper, not another spot fix: rc != 0 returns died-rcN, which
# fails any expected-answer comparison loudly with the reason in the string.
# Raise-EXPECTING checks (a raise exits nonzero by design) stay on their own
# capture: for those a crash produces different text and already goes red.
obs_gate_answer() {
    # $1 = program, $2 = head|tail, $3 = timeout seconds (default 60)
    local OGA_OUT OGA_RC
    OGA_OUT=$(obs_tmo "${3:-60}" $EIGS_BIN "$1" 2>&1); OGA_RC=$?
    if [ "$OGA_RC" -ne 0 ]; then echo "died-rc$OGA_RC"; return; fi
    if [ "$2" = head ]; then printf '%s\n' "$OGA_OUT" | head -1
    else printf '%s\n' "$OGA_OUT" | tail -1; fi
}
# Timeout runner for this section, resolved ONCE from the suite's own
# detection above (§32). Eight checks here spelled `timeout N` bare, bypassing
# the $EIGS_TMO convention the suite header defines PRECISELY because macOS
# has no timeout(1) — so on all four macOS CI legs (two of them the release
# workflow) those checks died rc=127 and the section went 23/45. Found by a
# blind critic (round 14) simulating timeout-absence over the extracted
# section; thirteen all-Linux rounds never saw it — the failure population
# lives on the machines you did not run (§46). Loud, not silent — the round-12
# rc-discipline turned every one into died-rc127 — but release-blocking.
# obs_tmo <seconds> <cmd...>: applies timeout/gtimeout when one exists, runs
# unbounded otherwise (the suite's standing fallback).
obs_tmo() {
    local OBS_TMO_S="$1"; shift
    if command -v timeout >/dev/null 2>&1; then timeout "$OBS_TMO_S" "$@"
    elif command -v gtimeout >/dev/null 2>&1; then gtimeout "$OBS_TMO_S" "$@"
    else "$@"; fi
}
# Exit status for the gate-DECISION rows (#2322). They grep the gate's stats
# line or a raise out of a pipeline, and `$(prog | grep -c ...)` keeps grep's
# status, never the program's: a run that printed the right stats and then hit
# a heap-use-after-free scored PASS. obs_cap runs the program ONCE, in this
# shell (so rc_expect's leak tally is not lost in a subshell), and records
# whether its exit is the expected one; obs_pick then reads the captured text,
# or answers exit-refused-rcN, which no expected value matches.
# obs_cap <want-rc> <all|err> <cmd...>: err keeps stderr alone (the stats line).
obs_cap() {
    local want="$1" which="$2"; shift 2
    if [ "$which" = err ]; then OBS_CAP=$("$@" 2>&1 >/dev/null); OBS_CAP_RC=$?
    else OBS_CAP=$("$@" 2>&1); OBS_CAP_RC=$?; fi
    if rc_expect "$want" "$OBS_CAP_RC" "$OBS_CAP"; then OBS_OK=1; else OBS_OK=0; fi
}
# obs_pick count ERE | open ERE | head | tail
obs_pick() {
    [ "$OBS_OK" = 1 ] || { echo "exit-refused-rc$OBS_CAP_RC"; return; }
    case "$1" in
        count) printf '%s\n' "$OBS_CAP" | grep -cE "$2" ;;
        open)  if printf '%s\n' "$OBS_CAP" | grep -qE "$2"; then echo open; else echo closed; fi ;;
        head)  printf '%s\n' "$OBS_CAP" | sed -n 1p ;;
        tail)  printf '%s\n' "$OBS_CAP" | sed -n '$p' ;;
    esac
}
# 2. The gate must CLOSE on a program with no observer surface. If this ever
#    reports "observed", the gate has silently stopped paying for itself and
#    every performance number attributed to it is stale.
printf 'x is 0\nfor i in range of 5:\n    x is x + i\nprint of x\n' > "$OBS_GATE_TMP/plain.eigs"
obs_cap 0 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/plain.eigs"; OBS_G1=$(obs_pick count 'obs-gate: unobserved')
check "gate CLOSES on a program with no observer surface" "$OBS_G1" "1"
# 3. And OPEN on a direct observer surface.
obs_cap 0 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$TESTS_DIR/test_observer_level_set.eigs"; OBS_G2=$(obs_pick count 'obs-gate: observed')
check "gate OPENS on a direct observer surface" "$OBS_G2" "1"
# 4. And OPEN on the INDIRECT form. `local r is observe` emits NO reader opcode —
#    it compiles to GET_NAME + CALL — so this passes only because the scan also
#    matches observer-read builtin names in the constant pool. An opcode-only
#    scan reports "unobserved" here and silently breaks aliased observer reads.
#    #1102: report is now reserved; observe still exercises the same mechanism.
printf 'x is 1.0\nlocal r is observe\nx is 2.0\nprint of (r of x)\n' > "$OBS_GATE_TMP/alias.eigs"
obs_cap 0 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/alias.eigs"; OBS_G3=$(obs_pick count 'obs-gate: observed')
check "gate OPENS on an aliased observe (no reader opcode emitted)" "$OBS_G3" "1"
# 5. The escape hatch, which is also the baseline arm for perf work: ONE
#    byte-identical binary serves both arms, so a measurement cannot be
#    confounded by a second build.
obs_cap 0 all env EIGS_OBS_GATE_STATS=1 EIGS_OBS_FORCE=1 $EIGS_BIN "$OBS_GATE_TMP/plain.eigs"; OBS_G4=$(obs_pick count 'obs-gate: observed')
check "EIGS_OBS_FORCE=1 reopens the gate" "$OBS_G4" "1"
# 6-8. The three misgating classes found by adversarial review. Each is
#    SILENT: the program runs, prints, and exits 0 while every observer query
#    returns a rest band. Each is asserted against the observed VALUE, not the
#    gate's own stats — in the spawn case the stats said "observed" while the
#    observation was being discarded, so a stats-only check would have passed.
#    Expected verdict is "moving" (an ordinary geometric climb).
# 6. Worker threads. obs_needed lived on EigsThread, which eigs_thread_attach
#    xcalloc's fresh per worker while only the spawning thread runs compile_ast,
#    so every assignment on a worker skipped observation. EIGS_OBS_FORCE=1 could
#    not rescue it either. The corpus differential was blind: its only
#    spawn+observer program asserts iteration counts, never report content.
printf 'shared is 1.0\n\ndefine worker() as:\n    shared is 2.0\n    shared is 4.0\n    shared is 8.0\n    return 1\n\nh is spawn of worker\nr is thread_join of h\nprint of (report of shared)\n' > "$OBS_GATE_TMP/spawn.eigs"
OBS_G5=$(obs_gate_answer "$OBS_GATE_TMP/spawn.eigs" tail)
check "worker-thread assignments are observed (gate is per-STATE, not per-thread)" "$OBS_G5" "moving"
# 7. eval compiles at RUNTIME, after this unit's assignments already ran, so its
#    scan cannot arrive in time. The source may not exist until it is built, so
#    the presence of eval at all is the signal.
printf 'x is 1.0\nx is 2.0\nx is 4.0\nx is 8.0\nprint of (eval of "report of x")\n' > "$OBS_GATE_TMP/ev.eigs"
OBS_G6=$(obs_gate_answer "$OBS_GATE_TMP/ev.eigs" tail)
check "eval of observer code sees the parent's earlier assignments" "$OBS_G6" "moving"
# 8. Same shape through load_file: parent assigns, THEN loads a module that
#    interrogates. Closed by pre-scanning string-literal load targets through
#    resolve_eigenscript_file (the resolver load_file itself uses).
printf 'print of (report of p)\n' > "$OBS_GATE_TMP/m.eigs"
printf 'p is 1.0\np is 2.0\np is 4.0\np is 8.0\nload_file of "%s/m.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/par.eigs"
OBS_G7=$(obs_gate_answer "$OBS_GATE_TMP/par.eigs" tail)
check "load_file'd module sees the parent's earlier assignments" "$OBS_G7" "moving"

# 9-16. The literal-load rule (#915 follow-up). `load_file` no longer forces the
#    gate open wholesale — a STRING-LITERAL target is scanned at the
#    parent's compile time, so the module's verdict lands before line 1 of the
#    parent runs. Check 8 above is the load-bearing half of that and stays
#    asserted on the VALUE. These check the boundary: what the rule must still
#    refuse. Every one of them is a case where being wrong is SILENT.
printf 'define lf_helper(a) as:\n    return a + 1\n' > "$OBS_GATE_TMP/mfree.eigs"
# 9. The positive case. Without this the whole change is unmeasured: it is the
#    only check here that fails if the source scan silently stops gating.
printf 'load_file of "%s/mfree.eigs"\nprint of (lf_helper of 1)\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_ok.eigs"
# The positive control must prove the program RAN before its "closed" verdict
# means anything: `grep -q ... || echo closed` is satisfied by silence, so a
# do-nothing binary passes it (executed by a blind critic). Require the
# program's own output first.
OBS_LFOK_OUT=$(obs_gate_answer "$OBS_GATE_TMP/lf_ok.eigs" tail)
if [ "$OBS_LFOK_OUT" = "2" ]; then
    obs_cap 0 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/lf_ok.eigs"; OBS_G8=$(obs_pick open 'obs-gate: observed')
else
    OBS_G8="fixture-did-not-run"
fi
check "a literal load of an observer-free module still GATES" "$OBS_G8" "closed"
# 10. A COMPUTED path is not a literal and nothing can resolve it. This is
#    recorded failure (1) of the token-era pre-scan, which silently skipped it.
printf 'local d is "%s"\nload_file of (d + "/mfree.eigs")\nprint of (lf_helper of 1)\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_computed.eigs"
obs_cap 0 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/lf_computed.eigs"; OBS_G9=$(obs_pick open 'obs-gate: observed')
check "a COMPUTED load path keeps the gate open" "$OBS_G9" "open"
# 11. ONE unrecognized use makes the WHOLE unit opaque — the fallback is an AND,
#    not an OR. Recorded failure (2): as an OR, one benign literal load disarmed
#    the fallback for every other load in the unit, so the bug got LESS likely
#    the simpler the program got and no corpus differential could have found it.
printf 'load_file of "%s/mfree.eigs"\nlocal d is "%s"\nload_file of (d + "/mfree.eigs")\nprint of (lf_helper of 1)\n' "$OBS_GATE_TMP" "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_mixed.eigs"
obs_cap 0 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/lf_mixed.eigs"; OBS_G10=$(obs_pick open 'obs-gate: observed')
check "one computed load poisons a unit that also has a literal one" "$OBS_G10" "open"
# 12. An ALIAS emits GET_NAME "load_file" outside the recognized shape.
printf 'local lf is load_file\nlf of "%s/mfree.eigs"\nprint of (lf_helper of 1)\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_alias.eigs"
obs_cap 0 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/lf_alias.eigs"; OBS_G11=$(obs_pick open 'obs-gate: observed')
check "an ALIASED load_file keeps the gate open" "$OBS_G11" "open"
# 14. TRANSITIVE: the parent's literal load reaches an observer two modules down.
#    Asserted on the VALUE — the gate's own stats cannot see a wrong answer.
printf 'print of (report of q)\n' > "$OBS_GATE_TMP/lf_inner.eigs"
printf 'load_file of "%s/lf_inner.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_mid.eigs"
printf 'q is 1.0\nq is 2.0\nq is 4.0\nq is 8.0\nload_file of "%s/lf_mid.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_deep.eigs"
OBS_G13=$(obs_gate_answer "$OBS_GATE_TMP/lf_deep.eigs" tail)
check "an observer TWO literal loads down still sees earlier assignments" "$OBS_G13" "moving"
# 15. A missing literal cannot be scanned, so it cannot be cleared either. (The
#    load still fails at runtime exactly as before; this asserts the DECISION.)
printf 'load_file of "%s/nope.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_missing.eigs"
obs_cap 1 all env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/lf_missing.eigs"; OBS_G14=$(obs_pick open 'obs-gate: observed')
check "an unresolvable literal load keeps the gate open" "$OBS_G14" "open"
# 16. A MUTUAL literal load recurses through the eager compile exactly as #496's
#    did through vm_execute. The depth bound must stop it, and stopping must set
#    the bit rather than give up quietly. The timeout is the real assertion here:
#    before the bound existed this was a C-stack SIGSEGV.
printf 'load_file of "%s/lf_b.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_a.eigs"
printf 'load_file of "%s/lf_a.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_b.eigs"
# The eager pass memoises resolved paths, so a mutual load now terminates by
# hitting the memo rather than by exhausting OBS_GATE_MAX_DEPTH — and with both
# modules observer-free, CLOSING the gate is the correct answer. Asserting the
# gate STATE here pinned an implementation detail that legitimately moved; the
# invariant that actually matters is that it terminates and both arms agree.
obs_tmo 20 $EIGS_BIN "$OBS_GATE_TMP/lf_a.eigs" > "$OBS_GATE_TMP/mut_g.out" 2>&1
OBS_MUT_RC=$?
EIGS_OBS_FORCE=1 obs_tmo 20 $EIGS_BIN "$OBS_GATE_TMP/lf_a.eigs" > "$OBS_GATE_TMP/mut_b.out" 2>&1
OBS_MUT_B_RC=$?
if [ "$OBS_MUT_RC" -eq 124 ]; then
    OBS_G15="hung"
elif ! rc_expect 1 "$OBS_MUT_RC" "$(cat "$OBS_GATE_TMP/mut_g.out")" \
     || ! rc_expect 1 "$OBS_MUT_B_RC" "$(cat "$OBS_GATE_TMP/mut_b.out")"; then
    # Both arms raise the circular-dependency error (exit 1). Two arms that
    # each print it and then append the same sanitizer report still compare
    # identical, so each arm's exit and report are judged first (#2322).
    OBS_G15="exit-refused-rc$OBS_MUT_RC/$OBS_MUT_B_RC"
else
    # Both arms degrading to the same nothing is not evidence (the vacuous-
    # reference trap). The reference arm must carry the circular-dependency
    # diagnostic this case is about. Check 17 one screen below already had this
    # guard; the pattern was not applied here until a critic ran both checks
    # against a do-nothing binary and watched this one pass.
    if grep -q 'circular dependency' "$OBS_GATE_TMP/mut_b.out"; then
        OBS_G15=$(cmp -s "$OBS_GATE_TMP/mut_g.out" "$OBS_GATE_TMP/mut_b.out" && echo identical || echo differs)
    else
        OBS_G15="reference-arm-vacuous"
    fi
fi
check "a MUTUAL literal load terminates, both arms identical" "$OBS_G15" "identical"
# 17. The source scan must stay silent. When this pass compiled the target,
#     a module containing `break` outside a loop printed its compile error TWICE
#     under the gate — once from the eager pre-pass and once when load_file
#     compiled it for real. The 417-program corpus differential was byte-identical
#     across both arms and could not see it, because no corpus program loads a
#     module that fails to compile. Asserted as a DIFFERENTIAL against the
#     baseline arm (EIGS_OBS_FORCE=1, same binary), not against a literal
#     expected string, so it also covers diagnostics added later.
printf 'break\n' > "$OBS_GATE_TMP/lf_broken.eigs"
printf 'load_file of "%s/lf_broken.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/lf_brokenpar.eigs"
EIGS_OBS_FORCE=1 $EIGS_BIN "$OBS_GATE_TMP/lf_brokenpar.eigs" > "$OBS_GATE_TMP/base.out" 2>&1
OBS_BRK_B_RC=$?
$EIGS_BIN "$OBS_GATE_TMP/lf_brokenpar.eigs" > "$OBS_GATE_TMP/gated.out" 2>&1
OBS_BRK_G_RC=$?
# A bare `cmp` passes vacuously when BOTH arms degrade to the same nothing (the
# vacuous-reference trap): with the fixture missing, both print the same "cannot
# read" and compare equal. Require the reference arm to carry the diagnostic
# this check is ABOUT before believing the comparison.
# Both arms exit 1 (the load raises), and each arm's exit and report are judged
# before the comparison, as check 16's are (#2322).
if ! rc_expect 1 "$OBS_BRK_B_RC" "$(cat "$OBS_GATE_TMP/base.out")" \
   || ! rc_expect 1 "$OBS_BRK_G_RC" "$(cat "$OBS_GATE_TMP/gated.out")"; then
    OBS_G16="exit-refused-rc$OBS_BRK_B_RC/$OBS_BRK_G_RC"
elif grep -q "'break' outside a loop" "$OBS_GATE_TMP/base.out"; then
    OBS_G16=$(cmp -s "$OBS_GATE_TMP/base.out" "$OBS_GATE_TMP/gated.out" && echo identical || echo differs)
else
    OBS_G16="reference-arm-vacuous"
fi
check "a module that fails to compile reports IDENTICALLY under the gate" "$OBS_G16" "identical"
# 18-20. TIME-OF-CHECK / TIME-OF-USE. The eager pre-pass reads a literal target
#     when the parent COMPILES; load_file reads it again when the call RUNS, and
#     the whole program runs in between. Found by a blind critic with two
#     executed repros, both silently wrong (`equilibrium` under the gate,
#     `moving` without it) — a rewrite of the module, and a nearer file SHADOWING
#     the resolved one. An earlier draft tried to enumerate the causes and
#     shipped a one-element path-changing denylist; the guard is now on the OUTCOME
#     (the observer bit flipping 0->1 at the load) and needs no such list.
# 18. Route A: the program rewrites the module between the two reads.
printf 'print of "idle"\n' > "$OBS_GATE_TMP/toc_mod.eigs"
printf 'x is 1.0\nx is 2.0\nx is 3.0\nwrite_text of ["%s/toc_mod.eigs", "print of (report of x)"]\nload_file of "%s/toc_mod.eigs"\n' "$OBS_GATE_TMP" "$OBS_GATE_TMP" > "$OBS_GATE_TMP/toc_a.eigs"
obs_cap 1 all $EIGS_BIN "$OBS_GATE_TMP/toc_a.eigs"; OBS_G17=$(obs_pick count 'reads observer state, but the observer gate was closed')
check "a module REWRITTEN between the two reads raises, not answers" "$OBS_G17" "1"
# 19. And the escape hatch named in that error must actually work — otherwise
#     the diagnostic sends the reader somewhere that does not help.
printf 'print of "idle"\n' > "$OBS_GATE_TMP/toc_mod.eigs"
OBS_G18_OUT=$(EIGS_OBS_FORCE=1 obs_tmo 60 $EIGS_BIN "$OBS_GATE_TMP/toc_a.eigs" 2>&1); OBS_G18_RC=$?
if [ "$OBS_G18_RC" -ne 0 ]; then OBS_G18="died-rc$OBS_G18_RC"; else OBS_G18=$(printf '%s\n' "$OBS_G18_OUT" | tail -1); fi
check "EIGS_OBS_FORCE=1 (named in the error) runs that program correctly" "$OBS_G18" "moving"
# 20. NEGATIVE CONTROL. A guard that fires on any rewrite would be its own bug:
#     rewriting a module to something that still does NOT observe must run.
printf 'print of "idle"\n' > "$OBS_GATE_TMP/toc_mod2.eigs"
printf 'x is 1.0\nwrite_text of ["%s/toc_mod2.eigs", "print of 42"]\nload_file of "%s/toc_mod2.eigs"\n' "$OBS_GATE_TMP" "$OBS_GATE_TMP" > "$OBS_GATE_TMP/toc_b.eigs"
obs_cap 0 all $EIGS_BIN "$OBS_GATE_TMP/toc_b.eigs"; OBS_G19=$(obs_pick tail)
check "a BENIGN rewrite of a loaded module still runs (no false positive)" "$OBS_G19" "42"
# 21-22. The guard must be PER-LOAD, not one-shot, and must not fire on a
#     conservative bail elsewhere. A first draft compared the monotonic observer
#     bit before/after the module compile; a blind critic broke it both ways.
# 21. ONE-SHOT: the error is catchable, so a `try:` around the first load left
#     the bit at 1 and every later load skipped the check — restoring the exact
#     silent-wrong answer the guard exists to stop.
printf 'print of "stub"\n' > "$OBS_GATE_TMP/dis_a.eigs"
printf 'print of "stub"\n' > "$OBS_GATE_TMP/dis_b.eigs"
printf 'x is 1.0\nx is 2.0\nx is 3.0\nwrite_text of ["%s/dis_a.eigs", "print of (report of x)"]\ntry:\n    load_file of "%s/dis_a.eigs"\ncatch e:\n    print of "caught"\nwrite_text of ["%s/dis_b.eigs", "print of (report of x)"]\nload_file of "%s/dis_b.eigs"\n' "$OBS_GATE_TMP" "$OBS_GATE_TMP" "$OBS_GATE_TMP" "$OBS_GATE_TMP" > "$OBS_GATE_TMP/disarm.eigs"
obs_cap 1 all $EIGS_BIN "$OBS_GATE_TMP/disarm.eigs"; OBS_G20=$(obs_pick count 'reads observer state, but the observer gate was closed')
check "catching the first raise does NOT disarm the guard for later loads" "$OBS_G20" "1"
# 22. OVER-BROAD: the eager pass bails conservatively for six reasons, only one
#     of which is staleness. `spawn` + a module that itself loads a module hit
#     the multithreaded bail and hard-errored with every clause of the message
#     false — and that shape is SHIPPED (lib/io.eigs loads lib/string.eigs).
printf 'print of "inner ok"\n' > "$OBS_GATE_TMP/fp_inner.eigs"
printf 'load_file of "%s/fp_inner.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/fp_mid.eigs"
printf 'define w() as:\n    return 1\nlocal t is spawn of w\nprint of (thread_join of t)\nload_file of "%s/fp_mid.eigs"\nprint of "no false positive"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/fp.eigs"
OBS_G21=$(obs_gate_answer "$OBS_GATE_TMP/fp.eigs" tail)
check "spawn + a nested literal load does not falsely raise" "$OBS_G21" "no false positive"
# 23-24. The DESCRIPTOR seam. Note what is NOT here: a check that a descriptor
#     READING host observer state raises. Three static guards were tried and each
#     broke either the self-hosting bridge or its own #737 fixture; the residual
#     is filed rather than half-guarded, so pinning a raise here would pin a
#     behaviour that does not exist.
# 23. COMPOSED SEAM — the case every other check misses because each exercises
#     ONE guard in isolation. A benign descriptor call arms the observer
#     mid-run; that arming must NOT be readable as "the gate was open all
#     along", or it disarms the load_file guard for the rest of the process.
#     Executed before the fix: one `vm_run_bytecode` of a chunk that reads
#     nothing turned a loud raise into a silent `equilibrium`.
printf 'print of "benign"\n' > "$OBS_GATE_TMP/comp_m.eigs"
printf 'x is 1.0\nfor i in range of 40:\n    x is x * 2.0\nlocal warm is vm_run_bytecode of [1, [0,0,0,40], [7]]\nlocal w is write_text of ["%s/comp_m.eigs", "print of (report of x)"]\nload_file of "%s/comp_m.eigs"\n' "$OBS_GATE_TMP" "$OBS_GATE_TMP" > "$OBS_GATE_TMP/composed.eigs"
#     Assert the RAISE, not byte-equality: a loud raise and a correct answer are
#     both sound but not identical, and comparing the arms would fail on the
#     very behaviour this pins. Before the fix this program printed
#     `equilibrium` and exited 0.
obs_cap 1 all $EIGS_BIN "$OBS_GATE_TMP/composed.eigs"; OBS_G22=$(obs_pick count 'reads observer state, but the observer gate was closed')
check "a mid-run arming does not disarm the load_file guard" "$OBS_G22" "1"
# 24. GATE-SENSITIVE, and DISCRIMINATING — the previous fixture was not.
#     It ended with a string-literal load of an observing module, which the
#     eager pass resolves at the PARENT's compile time and opens the gate on
#     before line 1 runs (2 units already `observed`), so the descriptor's
#     arming was never load-bearing and BOTH mechanisms it named could be
#     deleted with the section 27/27 green. A blind critic proved it decoration.
#     A discriminating fixture needs a descriptor whose OWN assembled bytecode
#     carries the reader: the host has no observer surface at all (gate closed,
#     0 observed), and the descriptor writes a geometric ramp into its own frame
#     slot with OBSERVE_ASSIGN_LOCAL then reads it back with REPORT_SLOT.
#     Verified against a build with the arming deleted: clean `diverging`,
#     mutant `equilibrium`.
#     Opcodes: CONST=0 SET_LOCAL=24 POP=35 RETURN=40 OBSERVE_ASSIGN_LOCAL=57
#     REPORT_SLOT=81.
#     The reader must live in a NESTED function chunk. A TOP-LEVEL descriptor
#     is handed the HOST env (callframe_init sets fn_env to it), so a slot write
#     there decrefs a live host binding — a heap-use-after-free, filed as a
#     pre-existing bug. A nested chunk gets a fresh call env, so its writes
#     address its own frame. Verified ASan-clean, and verified discriminating
#     against a build with the arming deleted: clean `diverging`, mutant
#     `equilibrium`.
#     CONST=0 SET_LOCAL=24 POP=35 CLOSURE=38 CALL=39 RETURN=40
#     OBSERVE_ASSIGN_LOCAL=57 REPORT_SLOT=81
{
  printf 'local fn is [['
  j=0; while [ $j -lt 24 ]; do printf '0, %d, 0, 57, 0, 0, 24, 0, 0, 35, ' "$j"; j=$((j+1)); done
  printf '81, 0, 0, 40], ['
  j=0; v=1; while [ $j -lt 24 ]; do [ $j -gt 0 ] && printf ', '; printf '%d.0' "$v"; v=$((v*2)); j=$((j+1)); done
  printf '], [], 0, "ramp", ["acc"]]\n'
  printf 'local mod is [38, 0, 0, 39, 0, 0, 40]\n'
  printf 'print of (vm_run_bytecode of [1, mod, [], [fn], 0, "<probe>", []])\n'
} > "$OBS_GATE_TMP/desc_arm.eigs"
obs_cap 0 err env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/desc_arm.eigs"; OBS_DESC_GATE=$(obs_pick count 'obs-gate: observed')
OBS_G23=$(obs_gate_answer "$OBS_GATE_TMP/desc_arm.eigs" tail)
# The gate must be CLOSED for this to mean anything — if the host opened it,
# the descriptor's arming is irrelevant and the check is back to decoration.
[ "$OBS_DESC_GATE" = "0" ] || OBS_G23="host-opened-the-gate($OBS_DESC_GATE)"
check "a descriptor ARMS the observer for its OWN writes (gate-sensitive)" "$OBS_G23" "diverging"
# 26-27. The source scan must leave the parent's history alone. The old eager
#     compile ran compile_node, which could arm the trace history channel.
#     Without restoring that flag, merely scanning a module
#     switched per-assignment recording on in the parent and changed its
#     temporal answers — so the SPELLING of a load path became semantically
#     load-bearing, and the behaviour was non-monotone in observation.
# 26. Literal and computed spellings of the SAME load must agree.
printf 'print of (str of (prev of x))\n' > "$OBS_GATE_TMP/arm_mod.eigs"
printf 'x is 1.0\nx is 2.0\nx is 3.0\nlocal m is load_file of "%s/arm_mod.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/arm_lit.eigs"
printf 'x is 1.0\nx is 2.0\nx is 3.0\nlocal p is "%s/arm_" + "mod.eigs"\nlocal m is load_file of p\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/arm_comp.eigs"
#     Both arms must carry EVIDENCE before their agreement means anything:
#     a bare equality is satisfied by two empty strings, so a do-nothing binary
#     scored "agree" on both of these (executed by a blind critic). The
#     pre-#915 answer here is `null`; requiring it makes the check discriminate.
OBS_ARM_LIT=$(obs_gate_answer "$OBS_GATE_TMP/arm_lit.eigs" head)
OBS_ARM_COMP=$(obs_gate_answer "$OBS_GATE_TMP/arm_comp.eigs" head)
if [ "$OBS_ARM_LIT" = "null" ] && [ "$OBS_ARM_COMP" = "null" ]; then
    OBS_G24="agree"
elif [ -z "$OBS_ARM_LIT" ] || [ -z "$OBS_ARM_COMP" ]; then
    OBS_G24="arm-produced-nothing"
else
    OBS_G24="differs($OBS_ARM_LIT/$OBS_ARM_COMP)"
fi
check "a literal and a computed load path give the same temporal answer" "$OBS_G24" "agree"
# 27. NON-MONOTONE control: adding an observer read must not REMOVE history.
#     The extra read opens the gate, which skips the eager pass — which used to
#     un-arm the name the pass had armed.
printf 'z is 7.0\nlocal r is report of z\nx is 1.0\nx is 2.0\nx is 3.0\nlocal m is load_file of "%s/arm_mod.eigs"\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/arm_more.eigs"
OBS_ARM_MORE=$(obs_gate_answer "$OBS_GATE_TMP/arm_more.eigs" head)
if [ "$OBS_ARM_LIT" = "null" ] && [ "$OBS_ARM_MORE" = "null" ]; then
    OBS_G25="agree"
elif [ -z "$OBS_ARM_LIT" ] || [ -z "$OBS_ARM_MORE" ]; then
    OBS_G25="arm-produced-nothing"
else
    OBS_G25="differs($OBS_ARM_LIT/$OBS_ARM_MORE)"
fi
check "asking the observer MORE does not yield LESS history" "$OBS_G25" "agree"
# 28-29. Two mechanisms that had NO check at all until a blind critic mutated
#     them away with the section still 27/27 green. (The third, the memo that
#     fixed a measured 7x DAG regression, was a one-off timing harness, now
#     retired: distinguishing it needs a timing ratio, and a timing
#     assertion in this suite would be flaky on a loaded 2-core box. Recorded
#     rather than faked.)
# 28. The speculative read is BOUNDED. Without the stat/S_ISREG guard a literal
#     load in an UNCALLED function blocks forever on a FIFO — the compiler dies
#     before vm_execute with nothing printed.
OBS_FIFO_DIR="$OBS_GATE_TMP/fifo"
mkdir -p "$OBS_FIFO_DIR"
if mkfifo "$OBS_FIFO_DIR/lazy.eigs" 2>/dev/null; then
    printf 'define never_called() as:\n    return load_file of "%s/lazy.eigs"\nprint of "alive"\n' "$OBS_FIFO_DIR" > "$OBS_GATE_TMP/fifo_par.eigs"
    OBS_G26=$(obs_gate_answer "$OBS_GATE_TMP/fifo_par.eigs" tail 10)
else
    OBS_G26="alive"   # no mkfifo on this platform; not a failure of the runtime
fi
check "a speculative load of a FIFO does not block the compiler" "$OBS_G26" "alive"
# 29. A scanned module's compile error must not clobber the parent's recorded
#     first error. Observable through --lint, which reads those fields: linting
#     a file whose literal load target is itself broken must still report the
#     PARENT's own diagnostic, not the module's.
printf 'break\n' > "$OBS_GATE_TMP/fe_mod.eigs"
printf 'load_file of "%s/fe_mod.eigs"\nx is\n' "$OBS_GATE_TMP" > "$OBS_GATE_TMP/fe_par.eigs"
#     EVIDENCE REQUIRED, like its neighbours 16/17/26/27. `grep -c fe_mod = 0`
#     is an absence assertion with nothing behind it: a --lint that prints
#     NOTHING AT ALL scores 0 and passes, so the check could not tell "the
#     module's error was suppressed" from "no diagnostic was produced". Found
#     by a blind critic. The parent's own error is `Parse error line 2:` on
#     fe_par, and requiring it is what makes the absence mean something.
obs_cap 1 all $EIGS_BIN --lint "$OBS_GATE_TMP/fe_par.eigs"; OBS_FE_OUT=$OBS_CAP
if [ "$OBS_OK" != 1 ]; then
    OBS_G27="exit-refused-rc$OBS_CAP_RC"
elif echo "$OBS_FE_OUT" | grep -q "fe_mod"; then
    OBS_G27="module-error-leaked"
elif [ -z "$OBS_FE_OUT" ]; then
    OBS_G27="lint-produced-nothing"
elif ! echo "$OBS_FE_OUT" | grep -q "fe_par"; then
    OBS_G27="no-parent-diagnostic"
elif ! echo "$OBS_FE_OUT" | grep -q "line 2"; then
    OBS_G27="parent-error-not-at-its-own-line"
else
    OBS_G27="parent-only"
fi
check "a scanned module's error does not leak into the parent's diagnostics" "$OBS_G27" "parent-only"
# 30. The speculative budget is live. The old eager pass compiled every literal
#     module twice (once here, once for real), and its per-file ceiling bounded
#     one read but not the TREE: 60 modules loaded from an UNCALLED function
#     took 14.2s and 61 MB for a program whose only executed statement is a
#     print. A cumulative per-thread budget caps that; once spent the pass
#     declines and the gate stays conservatively OPEN.
#     Asserted deterministically on the gate DECISION, not on wall time — a
#     timing assertion here would be flaky on a loaded 2-core box.
OBS_BUD_DIR="$OBS_GATE_TMP/budget"
mkdir -p "$OBS_BUD_DIR"
i=0
while [ $i -lt 24 ]; do
    # ~59 KiB apiece: twenty-four of them (1.4 MiB) exceed the 1 MiB budget.
    # Sized WITH the budget — see check 32 for why the budget is 1 MiB.
    awk -v n=$i 'BEGIN{for(j=0;j<1400;j++) printf "define pad_%d_%d(a) as:\n    return a + %d\n", n, j, j}' > "$OBS_BUD_DIR/m$i.eigs"
    i=$((i+1))
done
{ i=0; while [ $i -lt 24 ]; do printf 'load_file of "%s/m%d.eigs"\n' "$OBS_BUD_DIR" "$i"; i=$((i+1)); done; printf 'print of "done"\n'; } > "$OBS_GATE_TMP/budget.eigs"
printf 'load_file of "%s/m0.eigs"\nprint of "done"\n' "$OBS_BUD_DIR" > "$OBS_GATE_TMP/budget_ctl.eigs"
obs_cap 0 err obs_tmo 60 env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/budget.eigs"; OBS_G28=$(obs_pick open 'obs-gate: observed')
check "a literal-load tree past the speculative budget leaves the gate open" "$OBS_G28" "open"
# Verdict helper for the closed-expectation checks below (round 10). "closed"
# must be PROVEN, never inferred from silence: a planted abort() at 20 memo
# entries SIGABRT'd (rc=134, core dumped, nothing printed) on check 31's own
# fixture and the section ran 39/39 GREEN, because `grep -q observed || echo
# closed` scores any silent death as "closed" — stdout discarded, rc never
# read (mechanical-gates SS18: a crash rendered as silence). And memo
# populations >=17 entries exist ONLY in these fixtures, so a crash-at-scale
# bug in the memo cluster was invisible to the entire bar, ASan lane included
# (a sanitizer report contains no "observed" line either). Found by a blind
# critic, executed. "closed" now requires rc=0 AND the program's own marker on
# stdout AND >=1 `unobserved` line; every other outcome is its own verdict and
# fails the comparison loudly with the reason in the string.
obs_gate_closed_verdict() {
    # $1 = program, $2 = required stdout marker, $3 = timeout seconds
    local OGV_ERR OGV_OUT OGV_RC
    OGV_ERR=$(mktemp)
    OGV_OUT=$(EIGS_OBS_GATE_STATS=1 obs_tmo "${3:-60}" $EIGS_BIN "$1" 2>"$OGV_ERR"); OGV_RC=$?
    if grep -q 'obs-gate: observed' "$OGV_ERR"; then rm -f "$OGV_ERR"; echo open; return; fi
    if [ "$OGV_RC" -ne 0 ]; then rm -f "$OGV_ERR"; echo "died-rc$OGV_RC"; return; fi
    if ! printf '%s' "$OGV_OUT" | grep -q "$2"; then rm -f "$OGV_ERR"; echo no-output; return; fi
    if ! grep -q 'obs-gate: unobserved' "$OGV_ERR"; then rm -f "$OGV_ERR"; echo no-evidence; return; fi
    rm -f "$OGV_ERR"; echo closed
}
# 31. The budget counts bytes READ, not bytes REFERENCED. Charging on the way
#     past a memo HIT bills a shared module once per reference, so a DAG
#     exhausts the budget on files it never opens and the gate opens spuriously
#     — the defect the memo itself exists to prevent, re-made in the accounting.
#     Fixture is a DIAMOND: many thin parents sharing ONE ~59 KiB leaf. Unique
#     bytes stay far under the budget while referenced bytes run well over it,
#     so the two accountings give OPPOSITE verdicts and this discriminates.
#     Paired with its own control (the same leaf loaded once) so it cannot be
#     satisfied by a build that closes the gate unconditionally (§15).
OBS_DAG_DIR="$OBS_GATE_TMP/diamond"
mkdir -p "$OBS_DAG_DIR"
awk 'BEGIN{for(j=0;j<1400;j++) printf "define leaf_%d(a) as:\n    return a + %d\n", j, j}' > "$OBS_DAG_DIR/leaf.eigs"
i=0
while [ $i -lt 24 ]; do
    printf 'load_file of "%s/leaf.eigs"\ndefine p%s(a) as:\n    return a\n' "$OBS_DAG_DIR" "$i" > "$OBS_DAG_DIR/m$i.eigs"
    i=$((i+1))
done
{ i=0; while [ $i -lt 24 ]; do printf 'load_file of "%s/m%d.eigs"\n' "$OBS_DAG_DIR" "$i"; i=$((i+1)); done; printf 'print of "ok"\n'; } > "$OBS_GATE_TMP/diamond.eigs"
printf 'load_file of "%s/m0.eigs"\nprint of "ok"\n' "$OBS_DAG_DIR" > "$OBS_GATE_TMP/diamond_one.eigs"
OBS_G31=$(obs_gate_closed_verdict "$OBS_GATE_TMP/diamond.eigs" ok 60)
OBS_G31C=$(obs_gate_closed_verdict "$OBS_GATE_TMP/diamond_one.eigs" ok 60)
check "a shared module is charged once, not once per reference" "$OBS_G31" "closed"
check "control: that leaf loaded once also closes" "$OBS_G31C" "closed"

# 32. The speculative budget CLEARS THE REAL POPULATION. The budget is a
#     magic number, and the first value tried (256 KiB) landed INSIDE the
#     population it was supposed to sit above: lib/ui.eigs's transitive
#     literal-load closure is 287 KiB across 19 units, so the repo's own
#     largest module tree paid a quarter-megabyte of speculative compiling and
#     then lost the gate anyway. This pins the budget to the population rather
#     than to the number (§60) — if lib/ui grows past it, or someone lowers the
#     budget, this fails and the value gets re-picked deliberately.
#     #1056: use a stdlib request, not a cwd-relative path from the temporary
#     program. ui.eigs's internal loads use the same resolver.
printf 'load_file of "lib/ui.eigs"
print of "ok"
' > "$OBS_GATE_TMP/uitree.eigs"
OBS_G32=$(obs_gate_closed_verdict "$OBS_GATE_TMP/uitree.eigs" ok 120)
check "the largest real module tree (lib/ui) still gates closed" "$OBS_G32" "closed"
# 34. EIGS_OBS_FORCE follows the tree's flag convention: non-empty and not
#     starting "0" arms it. Read with a BARE getenv, `EIGS_OBS_FORCE=0` and
#     `EIGS_OBS_FORCE=` forced the gate OPEN — a documented control doing
#     exactly the opposite of what it says for anyone who spells "off" the
#     obvious way, while EIGS_STRICT and EIGS_VERIFY_SELF both got it right.
#     A bare getenv also laundered the old corpus oracle: its manifest recorded
#     force=${EIGS_OBS_FORCE:-0}, collapsing "unset" and "=0", so a "gated" arm
#     captured with EIGS_OBS_FORCE=0 ran the BASELINE and printed a provenance
#     line byte-identical to an honest run (found by a blind critic, executed
#     against a build with case OP_REPORT_NAME: deleted: honest 3 mismatches
#     rc=1, laundered "415 byte-identical" rc=0). The live corpus check is the
#     OBS arm of tools/jit_diff.sh.
#     All four spellings asserted in ONE verdict so a half-fix cannot pass.
OBS_FORCE_V=""
for OBS_FV in unset 0 EMPTY 1; do
    case "$OBS_FV" in
        unset) obs_cap 0 err env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/plain.eigs" ;;
        EMPTY) obs_cap 0 err env EIGS_OBS_GATE_STATS=1 EIGS_OBS_FORCE= $EIGS_BIN "$OBS_GATE_TMP/plain.eigs" ;;
        *)     obs_cap 0 err env EIGS_OBS_GATE_STATS=1 EIGS_OBS_FORCE="$OBS_FV" $EIGS_BIN "$OBS_GATE_TMP/plain.eigs" ;;
    esac
    OBS_FR=$(obs_pick head)
    case "$OBS_FR" in
        *unobserved*) OBS_FORCE_V="$OBS_FORCE_V$OBS_FV=off " ;;
        *observed*)   OBS_FORCE_V="$OBS_FORCE_V$OBS_FV=on " ;;
        *)            OBS_FORCE_V="$OBS_FORCE_V$OBS_FV=?$OBS_FR " ;;
    esac
done
check "EIGS_OBS_FORCE: only a non-empty non-0 value arms it" "$OBS_FORCE_V" "unset=off 0=off EMPTY=off 1=on "

# 35. WITNESS for the multithreaded precondition. The pass declines when the
#     process may be running more than one thread, because it walks and mutates
#     process-global compiler state (round 7: a heap-use-after-free in
#     arm_set_has under concurrent ext_http routes). That whole mechanism could
#     be DELETED with this section green — a blind critic mutated it away and
#     scored 30/30 — so per §37/§64 it was a claim, not a guard.
#     The observable is the gate DECISION, reachable without a sanitizer: a
#     module loaded AFTER a spawn is compiled while multithreaded, so scanning
#     its own literal load must bail and leave the unit `observed`. Verified
#     discriminating against the critic's mutant: clean 2, mutant 0.
#     Paired with a no-spawn control that must be 0, so a build that opens the
#     gate unconditionally fails instead of passing (§15).
#     RESIDUAL, stated exactly: this pins that the bail FIRES, not that the race
#     it prevents is absent. The latter needs make asan-http plus two concurrent
#     literal-load routes, which nothing in-tree runs.
#     #1147: the multithreaded mode now ENDS at the last join, so the witness
#     keeps its worker parked on recv across the load (the process really is
#     multithreaded there), and a third row loads after the join: the mode has
#     ended, so the gate is back to the no-spawn answer.
OBS_MT_DIR="$OBS_GATE_TMP/mt"
mkdir -p "$OBS_MT_DIR"
printf 'print of "inner ok"\n' > "$OBS_MT_DIR/inner.eigs"
printf 'load_file of "%s/inner.eigs"\n' "$OBS_MT_DIR" > "$OBS_MT_DIR/mid.eigs"
printf 'define w(ch) as:\n    return recv of ch\nlocal ch is channel of null\nlocal t is spawn of [w, ch]\nlocal m is load_file of "%s/mid.eigs"\nsend of [ch, 1]\nlocal j is thread_join of t\nprint of "done"\n' "$OBS_MT_DIR" > "$OBS_GATE_TMP/mt.eigs"
printf 'define w() as:\n    return 1\nlocal t is spawn of w\nlocal j is thread_join of t\nlocal m is load_file of "%s/mid.eigs"\nprint of "done"\n' "$OBS_MT_DIR" > "$OBS_GATE_TMP/mt_joined.eigs"
printf 'local m is load_file of "%s/mid.eigs"\nprint of "done"\n' "$OBS_MT_DIR" > "$OBS_GATE_TMP/mt_ctl.eigs"
obs_cap 0 err obs_tmo 60 env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/mt.eigs"; OBS_G35=$(obs_pick count 'obs-gate: observed')
obs_cap 0 err obs_tmo 60 env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/mt_joined.eigs"; OBS_G35J=$(obs_pick count 'obs-gate: observed')
obs_cap 0 err obs_tmo 60 env EIGS_OBS_GATE_STATS=1 $EIGS_BIN "$OBS_GATE_TMP/mt_ctl.eigs"; OBS_G35C=$(obs_pick count 'obs-gate: observed')
check "a literal load while a worker is live hits the multithreaded bail" "$OBS_G35" "2"
check "after the last join the same load no longer bails (#1147)" "$OBS_G35J" "0"
check "control: the same load with no spawn does not" "$OBS_G35C" "0"
# 36. The SAME convention for EIGS_OBS_GATE_STATS. Found by sweeping every
#     getenv site in src/ after fixing EIGS_OBS_FORCE, rather than assuming
#     that defect was isolated: these two are documented as adjacent rows of
#     one table in docs/OBSERVER.md and behaved DIFFERENTLY for "=0" — the
#     stats flag printed its output. (The sweep also found the counter-example
#     that stops this becoming a blanket rule: EIGS_TRACE=0 is not "tracing
#     off", it is a tape written to a file named `0`. Presence-only is correct
#     for value-carrying variables; it is wrong only for booleans.)
OBS_STATS_V=""
for OBS_SV in unset 0 EMPTY 1; do
    case "$OBS_SV" in
        unset) obs_cap 0 err $EIGS_BIN "$OBS_GATE_TMP/plain.eigs" ;;
        EMPTY) obs_cap 0 err env EIGS_OBS_GATE_STATS= $EIGS_BIN "$OBS_GATE_TMP/plain.eigs" ;;
        *)     obs_cap 0 err env EIGS_OBS_GATE_STATS="$OBS_SV" $EIGS_BIN "$OBS_GATE_TMP/plain.eigs" ;;
    esac
    OBS_SR=$(obs_pick count 'obs-gate:')
    case "$OBS_SR" in
        0) OBS_STATS_V="$OBS_STATS_V$OBS_SV=quiet " ;;
        exit-refused*) OBS_STATS_V="$OBS_STATS_V$OBS_SV=$OBS_SR " ;;
        *) OBS_STATS_V="$OBS_STATS_V$OBS_SV=prints " ;;
    esac
done
check "EIGS_OBS_GATE_STATS: only a non-empty non-0 value prints" "$OBS_STATS_V" "unset=quiet 0=quiet EMPTY=quiet 1=prints "
# 37. The memo keys on FILE IDENTITY, not on the path SPELLING.
#     resolve_eigenscript_file does not canonicalize (try_resolve_path is
#     access(2) plus a copy), so a string key gave ONE file N entries for N
#     spellings and the pass read, compiled and CHARGED it N times. Executed on
#     one 55,180-byte module written four NATURAL ways (relative, absolute, via
#     a symlink, ./-prefixed): 4 speculative opens where the oracle is 1; with
#     enough spellings the budget is spent on referenced rather than unique
#     bytes and the gate flips open. Same double-charge defect as check 31,
#     re-entering through the KEY instead of the ORDERING — and check 31 could
#     not see it, because its diamond writes the identical literal in every
#     parent. Found by a blind critic. Fixed by keying on (st_dev, st_ino).
#     RESIDUAL: the st_dev half of the key is UNTESTED here — dropping the dev
#     comparison survives this section on a single-filesystem box. Its failure
#     direction is conservative only (a cross-device false HIT skips a scan,
#     and a skipped scan's net is the load-time raise), so noted, not fixtured.
#     This is the EXACT COMPLEMENT of check 30: same statement count, same
#     referenced bytes, opposite verdict — 30 is N distinct FILES (must open),
#     37 is N distinct SPELLINGS of ONE file (must close). The pair
#     discriminates identity from arithmetic.
OBS_SPELL_DIR="$OBS_GATE_TMP/spell"
mkdir -p "$OBS_SPELL_DIR"
awk 'BEGIN{for(j=0;j<1400;j++) printf "define sp_%d(a) as:\n    return a + %d\n", j, j}' > "$OBS_SPELL_DIR/leaf.eigs"
{ i=0; while [ $i -lt 24 ]; do
      OBS_PAD=""; k=0; while [ $k -lt $i ]; do OBS_PAD="$OBS_PAD./"; k=$((k+1)); done
      printf 'load_file of "%s/%sleaf.eigs"\n' "$OBS_SPELL_DIR" "$OBS_PAD"
      i=$((i+1)); done
  printf 'print of "ok"\n'; } > "$OBS_GATE_TMP/spell.eigs"
OBS_G37=$(obs_gate_closed_verdict "$OBS_GATE_TMP/spell.eigs" ok 60)
check "24 spellings of ONE file are charged once (identity, not spelling)" "$OBS_G37" "closed"
# 38-39. The verdict helper's OWN controls (§64: a checker never shown to fail
#     is decoration). obs_gate_closed_verdict is now the sole judge for four
#     checks; gutted to `echo closed` it would pass all four and nothing above
#     catches a gutted helper — the count pin sees deleted checks, not blind
#     ones. Two planted inputs it MUST refuse to call closed:
# 38. A program that dies (here: raises, rc nonzero) is died-*, never closed.
printf 'raise of "boom"\n' > "$OBS_GATE_TMP/vh_die.eigs"
OBS_VH1=$(obs_gate_closed_verdict "$OBS_GATE_TMP/vh_die.eigs" ok 30)
case "$OBS_VH1" in died-*) OBS_VH1=died ;; esac
check "verdict helper: a dying program is never 'closed'" "$OBS_VH1" "died"
# 39. A program that exits 0 but never prints the required marker is
#     no-output, never closed — the compiler finishing is not the program
#     running.
printf 'x is 1\n' > "$OBS_GATE_TMP/vh_quiet.eigs"
OBS_VH2=$(obs_gate_closed_verdict "$OBS_GATE_TMP/vh_quiet.eigs" ok 30)
check "verdict helper: exit-0 without the marker is never 'closed'" "$OBS_VH2" "no-output"
# 40. IMPORT gating has a BEHAVIORAL witness. OP_IMPORT's reader-set membership
#     had none anywhere in the bar: a one-line DEMOTION (case OP_IMPORT: moved
#     to the return-0 group) was silent-wrong on a five-line program — the
#     forced arm answers `diverging`, the mutant answered `equilibrium`, rc=0 —
#     and passed [99u], the 416-program differential (no corpus program
#     interrogates a binding assigned before its first import), AND the sync
#     gate (whose walker then counted labels without binding them to their
#     return group; fixed, with a demotion selftest row). Found by a blind
#     critic, round 11. This is the #861 inversion the gate's header forbids,
#     on the exact seam the code marks as "the expected next change" — import
#     staying conservative is a CLAIM until something holds the line, and this
#     check is that line: whoever narrows import's rule must arrive with
#     machinery that keeps this answer right.
OBS_IMP_DIR="$OBS_GATE_TMP/imp"
mkdir -p "$OBS_IMP_DIR/lib"
printf 'x is 1.0\ndefine record(v) as:\n    x is v\ndefine finish() as:\n    print of (report of x)\n' > "$OBS_IMP_DIR/lib/probe.eigs"
printf 'import probe\nx is 1.0\nfor i in range of 40:\n    x is x * 2.0\n    probe.record of x\nprobe.finish of null\n' > "$OBS_IMP_DIR/host.eigs"
#     $EIGS_BIN is RELATIVE to the runner's cwd (src/), so it must be
#     absolutized before the cd — a relative binary under cd was already a
#     recorded probe trap this session, and it bit again right here on the
#     check's first run.
OBS_EIGS_ABS=$(cd "$(dirname "$EIGS_BIN")" && pwd)/$(basename "$EIGS_BIN")
OBS_G40_OUT=$(cd "$OBS_IMP_DIR" && obs_tmo 60 "$OBS_EIGS_ABS" host.eigs 2>&1); OBS_G40_RC=$?
if [ "$OBS_G40_RC" -ne 0 ]; then OBS_G40="died-rc$OBS_G40_RC"; else OBS_G40=$(printf '%s\n' "$OBS_G40_OUT" | head -1); fi
check "an imported module sees explicitly passed history (diverging)" "$OBS_G40" "diverging"
# 41. Check 30's own control (its open-expectation was the vacuity sibling of
#     the round-10 hole): the gate opened on a PARSE ERROR in a rotted fixture
#     exactly as it opens on a genuine budget exhaustion, so garbage awk
#     modules kept check 30 green while its fixture population tested nothing.
#     One module from the SAME population loaded alone is under budget and must
#     PROVE closed — if the generator rots, this goes red first.
OBS_G41=$(obs_gate_closed_verdict "$OBS_GATE_TMP/budget_ctl.eigs" done 60)
check "control: one budget-fixture module alone proves closed" "$OBS_G41" "closed"
# 42m. META: no NEW rc-blind answer capture may enter this section. The class
#     "prints the right answer, then crashes, scores PASS" bit three rounds
#     RUNNING (round 10 closed-verdicts, round 11 measure.sh, round 12 check
#     40 — written in the same commit as the round-11 fix). Prose did not stop
#     it; per the standing hooks-beat-advice rule a thrice-bitten mistake gets
#     a write-site gate. This greps THIS FILE's [99u] region for bare
#     `$EIGS_BIN ... | head/tail -1)` captures, and the count is pinned at 0:
#     the four it used to waive (OBS_G19 and three OBS_FR) read their exit
#     status through obs_cap since #2322 (and OBS_G19's waiver reason
#     described the wrong row: its program is the BENIGN rewrite, exit 0).
#     Everything must route through obs_gate_answer / obs_cap / the inline rc
#     pattern / obs_gate_closed_verdict; tools/child_exit_check.sh refuses an
#     unread capture of the binary suite-wide.
#     ANCHORED ON THE CAPTURE SHAPE, NOT THE BINARY'S NAME. The first version
#     grepped for `$EIGS_BIN ... | head -1)` — and the round-12 bug that
#     motivated this gate was spelled `"$OBS_EIGS_ABS" ... | head -1)`, so the
#     gate could not catch the very defect it was built for, and the natural
#     next accidental spelling (copying check 40's cd scaffolding, or a quoted
#     "$EIGS_BIN", or `head -n1`) evaded identically. Found by a blind critic
#     (round 13), plant-verified in both directions. The shape that matters is
#     "merged-stderr program output piped straight into a first/last-line
#     pick": that is what makes a capture rc-blind, whatever the binary
#     variable is called.
#     RESIDUAL, stated exactly (§45 — full closure is impossible): `2>&1 |
#     sed -n 1p`, `| awk NR==1`, `|& head -1`, and a pipeline with a second
#     filter stage all evade this regex. The gate targets the two ACCIDENTAL
#     spellings that have actually occurred (2>&1 and 2>/dev/null into a
#     head/tail first/last-line pick); an author actively dodging it is out
#     of scope — review is the layer for that.
OBS_META_N=$(sed -n '/^# \[99u\]/,/^OBS_GATE_RAN=/p' "$TESTS_DIR/run_all_tests.sh" \
    | grep -cE '(2>&1|2>/dev/null) *(>/dev/null *)?\| *(head|tail) +(-n *)?-?1\)')
check "no rc-blind answer capture in [99u] (none waived)" "$OBS_META_N" "0"
# 43. A fatal allocation failure loading a literal module must reach stderr.
#     The label below dates from the eager compiler, which used to redirect
#     fd 2. The observer pass now scans source bytes and the actual compile
#     runs on load. Check the message because the timeout wrapper alone can
#     print to stderr when the process aborts. ASan reserves its own address
#     space and cannot run under this limit.
OBS_G43_LABEL="a fatal OOM inside the muted window still reaches stderr"
OBS_G43_EXPECTED_SKIPS=0
if ASAN_OPTIONS=help=1 $EIGS_BIN --version 2>&1 | grep -q 'AddressSanitizer'; then
    OBS_G43_EXPECTED_SKIPS=1
    section_skip "$OBS_G43_LABEL (sanitizer build)"
elif ! ( ulimit -v 60000 2>/dev/null; printf 's is "xxxxxxxxxxxxxxxx"\nfor i in range of 23:\n    s is s + s\nprint of "grew"\n' > "$OBS_GATE_TMP/rl_probe.eigs"; obs_tmo 30 $EIGS_BIN "$OBS_GATE_TMP/rl_probe.eigs" >/dev/null 2>&1 ); then
    # The 128 MB doubling probe died under the limit, so run the OOM witness.
    OBS_OOM_DIR="$OBS_GATE_TMP/oom"
    mkdir -p "$OBS_OOM_DIR"
    awk 'BEGIN{for(j=0;j<12000;j++) printf "define oom_%d(a) as:\n    return a + %d\n", j, j}' > "$OBS_OOM_DIR/big.eigs"
    printf 'load_file of "%s/big.eigs"\nprint of "ok"\n' "$OBS_OOM_DIR" > "$OBS_GATE_TMP/oom_par.eigs"
    OBS_OOM_ERR=$( (ulimit -v 60000; obs_tmo 30 $EIGS_BIN "$OBS_GATE_TMP/oom_par.eigs") 2>&1 >/dev/null ); OBS_OOM_RC=$?
    if [ "$OBS_OOM_RC" -eq 0 ]; then
        OBS_G43="ran-clean-probe-vacuous"   # rlimit PROVABLY bites here, so a clean run means the fixture rotted — loud fail is right
    elif printf '%s' "$OBS_OOM_ERR" | grep -q 'out of memory'; then
        OBS_G43="oom-message-reaches-stderr"
    else
        OBS_G43="died-silently-rc$OBS_OOM_RC"
    fi
    check "$OBS_G43_LABEL" "$OBS_G43" "oom-message-reaches-stderr"
else
    # ulimit -v (RLIMIT_AS) is not enforced on this platform — macOS most
    # prominently — so the witness CANNOT discriminate here and a permanent
    # red would train people to ignore the section (§13). A visible SKIP,
    # exactly like the sanitizer arm above; the Linux release lane carries
    # this witness. Found by a blind critic (round 14): thirteen all-Linux
    # rounds never ran the four macOS CI legs, two of which are the release
    # workflow (§46).
    OBS_G43_EXPECTED_SKIPS=1
    section_skip "$OBS_G43_LABEL (rlimit not enforced on this platform)"
fi
# 45-50. #972's one measured residual: with the gate CLOSED the observe ops
#     (OBSERVE_ASSIGN_LOCAL / OBSERVE_NAME_POST) still dispatched into their
#     helpers — call, TOS decode, slot/name resolution — only to return at the
#     helper's own gate test (+18% module-level / +14% fn-level+JIT over
#     `unobserved:` at 20M iterations). The gate test is now hoisted ahead of
#     the helper call in the interpreter CASE bodies AND inlined by the JIT
#     emitter. `obs-gate: unobserved` cannot see the difference between
#     "skipped" and "called and returned at the gate", and the slot's `used`
#     flag cannot either (the helper never touched the slot in either case),
#     so the instrument is the observe-call TALLY EIGS_OBS_GATE_STATS=1 now
#     prints at exit: every entry into observer_slot_update[_num] /
#     observer_slot_sample[_num] / the two JIT observe helpers, counted BEFORE
#     each one's gate test. Closed -> exactly 0 after 1000 assignments; open
#     (a reader, or EIGS_OBS_FORCE=1) -> populated. Each verdict also carries
#     the program's ANSWER and, on the JIT arms, the thunk witness — a loop
#     that never got a thunk would score 0 calls while running interpreted
#     (the inline-vs-measure trap), so `jit=compiled` is part of the verdict
#     on x86_64 (elsewhere the JIT arms still run and are labelled jit=n/a).
#     Planted fault (either hoist deleted): the interpreter arm reports
#     calls=1000, the JIT arm calls=1000 — verified red for both before
#     landing.
printf 'x is 0.0\nfor i in range of 1000:\n    x is x + 1.5\nprint of x\n' > "$OBS_GATE_TMP/hoist_mod.eigs"
printf 'define run as:\n    x is 0.0\n    for i in range of 1000:\n        x is x + 1.5\n    return x\nprint of (run of [])\n' > "$OBS_GATE_TMP/hoist_fn.eigs"
printf 'define run as:\n    x is 0.0\n    for i in range of 1000:\n        x is x + 1.5\n    print of (report of x)\n    return x\nprint of (run of [])\n' > "$OBS_GATE_TMP/hoist_reader.eigs"
# obs_hoist_verdict <jit|interp> <program> [env...] -> "<answer>/calls=<0|populated|N>/jit=<compiled|none|n/a|off>"
obs_hoist_verdict() {
    local OHV_MODE="$1" OHV_PROG="$2"; shift 2
    local OHV_OUT OHV_RC OHV_ANS OHV_CALLS OHV_JIT
    if [ "$OHV_MODE" = jit ]; then
        OHV_OUT=$(env "$@" EIGS_OBS_GATE_STATS=1 EIGS_JIT_STATS=1 EIGS_JIT_OSR_THRESHOLD=1 $EIGS_BIN "$OHV_PROG" 2>&1); OHV_RC=$?
    else
        OHV_OUT=$(env "$@" EIGS_OBS_GATE_STATS=1 EIGS_JIT_OFF=1 $EIGS_BIN "$OHV_PROG" 2>&1); OHV_RC=$?
    fi
    if [ "$OHV_RC" -ne 0 ]; then echo "died-rc$OHV_RC"; return; fi
    OHV_ANS=$(printf '%s\n' "$OHV_OUT" | grep -v '^obs-gate:\|^\[jit\]' | tail -1)
    OHV_CALLS=$(printf '%s\n' "$OHV_OUT" | sed -n 's/^obs-gate: observe-calls \([0-9]*\)$/\1/p')
    : "${OHV_CALLS:=missing}"
    if [ "$OHV_CALLS" != missing ] && [ "$OHV_CALLS" -ge 1000 ] 2>/dev/null; then OHV_CALLS=populated; fi
    if [ "$OHV_MODE" = jit ]; then
        if [ "$JIT_BACKEND" = jit-backend=none ]; then OHV_JIT="n/a"
        elif printf '%s\n' "$OHV_OUT" | grep -qE '^\[jit\] scanned=[0-9]+ compiled=[1-9]'; then OHV_JIT=compiled
        else OHV_JIT=none; fi
    else OHV_JIT=off; fi
    echo "$OHV_ANS/calls=$OHV_CALLS/jit=$OHV_JIT"
}
OBS_HOIST_JIT_EXPECT=compiled; [ "$JIT_BACKEND" = jit-backend=x86-64 ] || OBS_HOIST_JIT_EXPECT="n/a"
# 45. Interpreter, module-level names (OBSERVE_NAME_POST): closed -> no calls.
OBS_G44=$(obs_hoist_verdict interp "$OBS_GATE_TMP/hoist_mod.eigs")
check "gate closed: OBSERVE_NAME_POST never enters the observer (interpreter)" "$OBS_G44" "1500.0/calls=0/jit=off"
# 46. Interpreter, fn-local slots (OBSERVE_ASSIGN_LOCAL): closed -> no calls.
OBS_G45=$(obs_hoist_verdict interp "$OBS_GATE_TMP/hoist_fn.eigs")
check "gate closed: OBSERVE_ASSIGN_LOCAL never enters the observer (interpreter)" "$OBS_G45" "1500.0/calls=0/jit=off"
# 47. JIT, module-level names: the emitter's inline gate test skips the helper.
OBS_G46=$(obs_hoist_verdict jit "$OBS_GATE_TMP/hoist_mod.eigs")
check "gate closed: the JIT skips jit_helper_observe_name_post (thunk witnessed where a backend exists)" "$OBS_G46" "1500.0/calls=0/jit=$OBS_HOIST_JIT_EXPECT"
# 48. JIT, fn-local slots.
OBS_G47=$(obs_hoist_verdict jit "$OBS_GATE_TMP/hoist_fn.eigs")
check "gate closed: the JIT skips jit_helper_observe_assign_local (thunk witnessed where a backend exists)" "$OBS_G47" "1500.0/calls=0/jit=$OBS_HOIST_JIT_EXPECT"
# 49. Control — a reader opens the gate at compile time and the same JIT'd loop
#     must then RECORD (populated tally, `diverging` verdict on the ramp). A
#     do-nothing counter or a gate test that skips the call unconditionally
#     scores 0 here and goes red.
OBS_G48=$(obs_hoist_verdict jit "$OBS_GATE_TMP/hoist_reader.eigs")
check "control: with a reader the JIT'd loop still records every assignment" "$OBS_G48" "1500.0/calls=populated/jit=$OBS_HOIST_JIT_EXPECT"
# 50. Control — EIGS_OBS_FORCE=1 opens the gate from process start on the
#     read-free program; the interpreter's hoisted test must see it open.
OBS_G49=$(obs_hoist_verdict interp "$OBS_GATE_TMP/hoist_mod.eigs" EIGS_OBS_FORCE=1)
check "control: EIGS_OBS_FORCE=1 still records the read-free program (interpreter)" "$OBS_G49" "1500.0/calls=populated/jit=off"
# The count pin itself (§37). Also the vacuity floor: a section that ran zero
# checks is not a section that passed.
TOTAL=$((TOTAL + 1))
OBS_GATE_RAN=$((TOTAL - 1 - OBS_GATE_TOTAL_BEFORE))
OBS_GATE_SKIPPED=$((SKIPPED - OBS_GATE_SKIPPED_BEFORE))
if [ "$((OBS_GATE_RAN + OBS_GATE_SKIPPED))" -eq "$OBS_GATE_EXPECTED_CHECKS" ] && [ "$OBS_GATE_SKIPPED" -eq "$OBS_G43_EXPECTED_SKIPS" ]; then
    PASS=$((PASS + 1)); echo "  PASS: section [99u] accounted for $OBS_GATE_EXPECTED_CHECKS pinned checks ($OBS_GATE_RAN ran, $OBS_GATE_SKIPPED skipped)"
else
    FAIL=$((FAIL + 1))
    printf '  FAIL: section [99u] ran %d checks and skipped %d (expected %d rows, %d skipped)\n' \
        "$OBS_GATE_RAN" "$OBS_GATE_SKIPPED" "$OBS_GATE_EXPECTED_CHECKS" "$OBS_G43_EXPECTED_SKIPS"
fi
rm -rf "$OBS_GATE_TMP"
echo ""

# [99u+] Observer gate, the `import` half (#1046 / #915). OP_IMPORT left the
# reader set: a literal import target is resolved at the importer's compile
# time through eigs_import_resolve (the ONE resolver OP_IMPORT calls) and
# scanned like a literal load_file target, and the constant-pool string
# match became a match on OP_GET_NAME operands, so string DATA never arms.
# The fixture pins both halves AND the invariant #915's last comment names:
# explicitly passed history stays visible to an imported reader, asserted
# on the VALUE (diverging), plus the import-time raise for a module rewritten
# between scan and import. Count pinned by the child's PLAN line
# (child_plan_ok): a check added or deleted without moving the number goes
# red here.
echo "[99u+] Observer gate: import half + string data (#1046)"
OBSIMP_OUT=$(bash "$TESTS_DIR/test_obs_gate_import.sh" 2>&1); OBSIMP_RC=$?
OBSIMP_PASS=$(echo "$OBSIMP_OUT" | grep -c "^PASS:" || true)
OBSIMP_FAIL=$(echo "$OBSIMP_OUT" | grep -c "^FAIL:" || true)
TOTAL=$((TOTAL + 1))
if child_plan_ok "$OBSIMP_OUT" "$OBSIMP_RC" "^PASS:" "^FAIL:"; then
    PASS=$((PASS + 1))
    echo "  PASS: all $OBSIMP_PASS import-gate checks"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: observer gate import half (rc=$OBSIMP_RC, $OBSIMP_PASS/${CHILD_PLAN:-no-plan} checks passed)"
    echo "$OBSIMP_OUT" | grep -E "^FAIL:|SUMMARY" | sed 's/^/    /'
fi
echo ""

# [100] Worker-thread JIT lifetime (#296). A shared chunk that gets hot and
# JIT-compiles ON a worker must not leave chunk->jit_code dangling when that
# worker exits (its per-thread JIT code arena is munmap'd at detach). Crashed
# (SEGV) at scale before the fix; gated rc_ok so a regression (crash) fails.
echo "[100] Worker-Thread JIT Lifetime (#296)"
check_eigs_suite "main check after worker joins (float)" test_spawn_jit.eigs "All tests passed" check
jit_fixture_path test_spawn_jit_int || exit 1
check_eigs_suite "main check after worker joins (int)" "$JIT_FIXTURE_PATH" "All tests passed" check

# [101] Threaded cycle-GC: env<->closure cycles created on worker threads must be
# reclaimed at exit (per-state lock-guarded collector registry; collection runs
# once workers are joined). A regression that drops MT-created cycles surfaces as
# an ASan leak here -> bumps the tolerated-leak tally, not a marker failure.
echo "[101] Threaded Cycle-GC (worker-created cycles collected)"
check_eigs_suite "worker closure cycles reclaimed at exit" test_spawn_gc.eigs "All tests passed"

# [101a] #1147: the collector resumes MID-RUN once every worker is joined, not
# only at exit. Peak-RSS ratio of a closure-cycle loop after spawn+join vs the
# same loop with no spawn (bound 3x; 12x before the fix), a live-worker witness
# that must exceed 4x (the measurement can see the leak), and exact results
# across join -> collect -> spawn again.
echo "[101a] Collector resumes after the last join (#1147)"
SGR_OUTPUT=$(CHILD_TALLY=SPAWN_GC_RESUME bash "$TESTS_DIR/test_spawn_gc_resume.sh" 2>&1); SGR_RC=$?
child_counts SGR "$SGR_OUTPUT"
[ "$SGR_RC" -ne 0 ] && [ "$SGR_FAIL" -eq 0 ] && SGR_FAIL=1
child_plan_ok "$SGR_OUTPUT" "$SGR_RC" "^(  )?PASS:" "^(  )?FAIL:" || { [ "$SGR_FAIL" -gt 0 ] || SGR_FAIL=1; echo "  FAIL: spawn-gc-resume child plan: $CHILD_PLAN_ERROR"; }
TOTAL=$((TOTAL + SGR_PASS + SGR_FAIL)); PASS=$((PASS + SGR_PASS)); FAIL=$((FAIL + SGR_FAIL))
if [ "$SGR_FAIL" -gt 0 ]; then echo "  FAIL: collector resume after join"; echo "$SGR_OUTPUT" | grep -E "FAIL:|peak RSS|growth over" | head -5; else echo "  PASS: all $SGR_PASS collector-resume checks ($(echo "$SGR_OUTPUT" | grep 'growth over' | sed 's/^ *//'))"; fi
echo ""

# [102] Parallel shared-chunk execution correctness (#297). Workers spawned all
# at once (genuine parallelism) run the same chunks concurrently; the inline
# caches / JIT counters / lazy name-hash / multithreaded-flag write are shared
# state that raced (a torn IC write could give a wrong cache hit). Pins correct
# results; TSan-cleanliness verified out of band.
echo "[102] Parallel Shared-Chunk Execution (#297)"
check_eigs_suite "concurrent workers, same chunks, exact results" test_spawn_parallel.eigs "All tests passed"

# [102aa] libc's drand48 family has process-global state.  Two simultaneous
# 100,000-draw workers must have no exact overlap; the TSan gate repeats this
# three times while also rejecting sanitizer reports (#1150).
echo "[102aa] Concurrent Random Stream Serialization (#1150)"
check_eigs_suite "parallel random streams have no duplicate draws" random_mt_no_duplicates.eigs "All tests passed"

# [102a] #1439: the MT safety gate must not leave main-thread temporal
# assignments stamped with the last pre-spawn line. The worker stays parked
# until both writes and the query have completed; TSan covers the same case.
echo "[102a] Main-thread temporal lines while a worker is live (#1439)"
check_eigs_suite "live worker preserves main-thread temporal assignment lines" test_spawn_temporal.eigs "All tests passed"

# [103] Exit must not hang on a channel-blocked worker (#303). handle_table_drain
# closes+wakes channels before joining; a recv-blocked worker on a never-closed
# channel must wake and let the program exit (this test times out if it regresses).
echo "[103] Spawn/Channel Exit (no hang on blocked worker, #303)"
check_eigs_suite "recv-blocked worker doesn't hang exit" test_spawn_channel_exit.eigs "All tests passed"

# [103a] #1112: the same program under EIGS_REPLAY -- the worker's `recv` is
# refused at the replay boundary (#148), and that refusal, raised on a worker
# with no VM (a builtin spawned directly), died by SIGSEGV in
# vm_print_stack_trace. A boundary refusal is a clean rc-1 exit, never a
# signal; an uncaught death on a spawn()ed worker fails the process (the #493
# rule for tasks). Child script: every #148 builtin as a direct worker, both
# tiers on the repro, plus the caught/exit-of-N/clean positive controls.
echo "[103a] Replay boundary refusal is a clean exit; worker death fails the run (#1112)"
RBE_OUTPUT=$(CHILD_TALLY=REPLAY_BOUNDARY_EXIT bash "$TESTS_DIR/test_replay_boundary_exit.sh" 2>&1); RBE_RC=$?
child_counts RBE "$RBE_OUTPUT"
[ "$RBE_RC" -ne 0 ] && [ "$RBE_FAIL" -eq 0 ] && RBE_FAIL=1
child_plan_ok "$RBE_OUTPUT" "$RBE_RC" "^(  )?PASS:" "^(  )?FAIL:" || { [ "$RBE_FAIL" -gt 0 ] || RBE_FAIL=1; echo "  FAIL: replay-boundary child plan: $CHILD_PLAN_ERROR"; }
TOTAL=$((TOTAL + RBE_PASS + RBE_FAIL)); PASS=$((PASS + RBE_PASS)); FAIL=$((FAIL + RBE_FAIL))
if [ "$RBE_FAIL" -gt 0 ]; then echo "  FAIL: replay boundary exit contract"; child_failures "$RBE_OUTPUT" | head -5; else echo "  PASS: all $RBE_PASS replay-boundary exit checks (rc 1, no signal, both tiers)"; fi
echo ""

echo "[103b] thread_join propagates worker errors (#1745/#493)"
check_thread_exit() {
    TOTAL=$((TOTAL + 1))
    local file="$1" want_rc="$2" marker="$3" out rc
    out=$(./eigenscript "../tests/$file" </dev/null 2>&1); rc=$?
    if rc_expect "$want_rc" "$rc" "$out" && echo "$out" | grep -q "$marker"; then
        echo "  PASS: thread exit contract — $file (rc=$rc)"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: thread exit contract — $file (rc=$rc, want=$want_rc, no sanitizer report)"
        printf '%s\n' "$out" | eigs_failure_output
        FAIL=$((FAIL + 1))
    fi
}
check_thread_exit thread_exit_join_catch.eigs      0 "JOIN_CAUGHT"
check_thread_exit thread_exit_join_throw_value.eigs 0 "JOIN_VALUE_CAUGHT"
check_thread_exit thread_exit_join_uncaught.eigs   1 "missing_thread_join_uncaught"
check_thread_exit thread_exit_unjoined_death.eigs  1 "MARK_END"

echo "[104] Cooperative Tasks (#408)"
# #408 cooperative task layer: spawn/alive/yield/join/deadlock + leak-clean
# teardown of suspended/killed tasks (including heap values on saved stacks).
check_eigs_suite "cooperative tasks: yield/join/deadlock/teardown (#408)" test_tasks.eigs "All tests passed"
# #533: task loops must stay interpreted past the OSR threshold (lowered here
# so the recv loop crosses it fast) — a mid-task OSR compile made task_recv
# return its placeholder null and corrupted the task at the next call site.
EIGS_JIT_OSR_THRESHOLD=20 check_eigs_suite "task loops stay interpreted past the OSR threshold (#533)" test_task_osr.eigs "task-osr: all passed"
check_eigs_suite "sleeper wake order is allocation-history-independent (#535)" test_task_sleep_order.eigs "sleeper-order: all passed"

# lib/sync — cooperative-task lock gives mutual exclusion across yield points
# (#488): unlocked non-atomic RMW loses updates, the lock closes the race,
# with_lock releases + re-raises on abort.
check_eigs_suite "lib/sync cooperative locks (#488)" test_sync.eigs "All tests passed"

# lib/supervise — observer-native supervision over the #408 task layer (#409):
# a wedged worker (alive, progress frozen) is detected via its observer
# trajectory and restarted; a crashed worker is restarted; a healthy worker is
# left alone; restart-intensity is capped.
check_eigs_suite "lib/supervise observer supervision (#409)" test_supervise.eigs "All tests passed"

# #408 determinism-by-construction: a task program with cooperative yields must
# print byte-identically on two fresh processes (the signature property — the
# interleaving is a pure function of program order, no tape).
TOTAL=$((TOTAL + 1))
DET1=$(./eigenscript ../examples/task_pipeline.eigs </dev/null 2>&1)
DET1_RC=$?
check_program_status "Task pipeline first run completed" "$DET1_RC" "$DET1"
DET2=$(./eigenscript ../examples/task_pipeline.eigs </dev/null 2>&1)
DET2_RC=$?
check_program_status "Task pipeline second run completed" "$DET2_RC" "$DET2"
if [ "$DET1" = "$DET2" ] && echo "$DET1" | grep -q "= 120"; then
    echo "  PASS: cooperative tasks replay byte-identically (#408 determinism)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: task interleaving diverged between runs (#408 determinism)"
    FAIL=$((FAIL + 1))
fi

# #408 increment 3: task_sleep on a LOGICAL clock must be
# deterministic (identical on two fresh processes), replay byte-identically,
# and — since the clock is not a nondet source — record ZERO tape 'N' records.
TOTAL=$((TOTAL + 1))
VT_EX=../examples/task_virtual_time.eigs
VT_TAPE=$(mktemp -t eigs_vt.XXXXXX)
VTA=$(./eigenscript "$VT_EX" </dev/null 2>&1)
VTA_RC=$?
check_program_status "Virtual-time first run completed" "$VTA_RC" "$VTA"
VTB=$(./eigenscript "$VT_EX" </dev/null 2>&1)
VTB_RC=$?
check_program_status "Virtual-time second run completed" "$VTB_RC" "$VTB"
EIGS_TRACE="$VT_TAPE" ./eigenscript "$VT_EX" </dev/null >/dev/null 2>&1
VTR=$(EIGS_REPLAY="$VT_TAPE" ./eigenscript "$VT_EX" </dev/null 2>&1)
VTR_RC=$?
check_program_status "Virtual-time replay completed" "$VTR_RC" "$VTR"
VT_NREC=$(grep -c '^N ' "$VT_TAPE" 2>/dev/null)
rm -f "$VT_TAPE"
if [ "$VTA" = "$VTB" ] && [ "$VTA" = "$VTR" ] && [ "$VT_NREC" -eq 0 ] && \
   echo "$VTA" | grep -q "timeout"; then
    echo "  PASS: virtual time is deterministic, replays, records zero nondet (#408 inc3)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: virtual time diverged/replayed wrong/leaked nondet (rec=$VT_NREC)"
    FAIL=$((FAIL + 1))
fi

# #408 increment 4 seeded scheduling: task_sched_seed makes the scheduler pick
# the next ready task from a seeded PRNG. The seeded schedule must be identical
# on two fresh processes, replay byte-identically, record ZERO tape 'N' records,
# and differ from the FIFO round-robin order (proving the seed actually reorders).
TOTAL=$((TOTAL + 1))
SS_EX=../examples/task_seeded_schedule.eigs
SS_TAPE=$(mktemp -t eigs_ss.XXXXXX)
SSA=$(./eigenscript "$SS_EX" </dev/null 2>&1)
SSA_RC=$?
check_program_status "Seeded-schedule first run completed" "$SSA_RC" "$SSA"
SSB=$(./eigenscript "$SS_EX" </dev/null 2>&1)
SSB_RC=$?
check_program_status "Seeded-schedule second run completed" "$SSB_RC" "$SSB"
EIGS_TRACE="$SS_TAPE" ./eigenscript "$SS_EX" </dev/null >/dev/null 2>&1
SSR=$(EIGS_REPLAY="$SS_TAPE" ./eigenscript "$SS_EX" </dev/null 2>&1)
SSR_RC=$?
check_program_status "Seeded-schedule replay completed" "$SSR_RC" "$SSR"
SS_NREC=$(grep -c '^N ' "$SS_TAPE" 2>/dev/null)
rm -f "$SS_TAPE"
if [ "$SSA" = "$SSB" ] && [ "$SSA" = "$SSR" ] && [ "$SS_NREC" -eq 0 ] && \
   [ "$SSA" = '["b", "c", "a", "b", "c", "a"]' ]; then
    echo "  PASS: seeded scheduling is deterministic, replays, reorders vs FIFO (#408 inc4)"
    PASS=$((PASS + 1))
else
    echo "  FAIL: seeded scheduling diverged/replayed wrong/leaked nondet (rec=$SS_NREC, out=$SSA)"
    FAIL=$((FAIL + 1))
fi

# #493 exit-code contract + #483 deadlock leak lock. These assert PROCESS exit
# behavior (not in-language assertions), so they run as a dedicated harness: an
# unjoined uncaught task death fails the process; joining+catching recovers; a
# deliberate task_kill does not fail; a mutual-join deadlock is loud. Every case
# must also be leak-clean under the ASan build (the exact paths #483 covers) —
# any sanitizer report here, a leak as well as a hard one, fails: stricter than
# the tolerated global tally. It used to reject only the literal string
# LeakSanitizer, so an AddressSanitizer report at rc 1 passed (#2306).
# args: file  expected_rc  marker
check_task_exit() {
    TOTAL=$((TOTAL + 1))
    local file="$1" want_rc="$2" marker="$3" out rc cte_cls
    out=$(./eigenscript "../tests/$file" </dev/null 2>&1); rc=$?
    lsan_classify "$out"; cte_cls=$?
    if [ "$cte_cls" -eq 2 ] && [ "$rc" -eq "$want_rc" ] && echo "$out" | grep -q "$marker"; then
        echo "  PASS: task exit contract — $file (rc=$rc)"
        PASS=$((PASS + 1))
    else
        echo "  FAIL: task exit contract — $file (rc=$rc, want=$want_rc, sanitizer=$(lsan_classify_name "$out"), want none)"
        printf '%s\n' "$out" | eigs_failure_output
        FAIL=$((FAIL + 1))
    fi
}
check_task_exit task_exit_unjoined_death.eigs 1 "MARK_END"         # #493 strict: main completes, rc 1
check_task_exit task_exit_join_catch.eigs     0 "undefined_name"   # #493 caught: rc 0
check_task_exit task_exit_killed.eigs         0 "MARK_END"         # #493 kill: rc 0
check_task_exit task_exit_other_try.eigs       1 "at die"           # #1808: another task's try cannot suppress the trace
# task_exit_detached_death.eigs moved to [104b] (tests/sections/104b-task-death-fail-fast-1736.sh):
# #1736 flipped it — a DETACHED death now stops the program, so MARK_END must NOT print.
check_task_exit task_deadlock.eigs            1 "deadlock"         # #483 leak-clean (main's suspended slice) + #509 uncaught loud
check_task_exit task_deadlock_worker_try.eigs 1 "deadlock"         # #509: deadlock goes to MAIN; a worker's try doesn't catch it

# [105] Builtin contract fixes (#312 negative indices, #316 predicate
# type-rejection, #317 min/max N-ary reduction) + #314: a directory as the
# script path must take the clean cannot-read-file exit, not xmalloc's
# fatal-OOM SIGABRT (ftell on a directory reports LONG_MAX).
echo "[105b] Builtin Contracts (#312/#314/#316/#317)"
# #1361 EIGS_STRICT=0: pins max(["a",5])=0 and index_of/contains/starts_with/ends_with non-string misses (-1/0).
suite_program_run test_builtin_contracts.eigs check_eigs_suite "negative indices, predicate rejection, min/max reduction" test_builtin_contracts.eigs "All tests passed"
TOTAL=$((TOTAL + 1))
DIR_OUT=$(./eigenscript ../tests 2>&1); DIR_RC=$?
if rc_expect 1 "$DIR_RC" "$DIR_OUT" && echo "$DIR_OUT" | grep -q "cannot read file"; then
    PASS=$((PASS + 1))
    echo "  PASS: directory script arg exits 1 with a clean error"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: directory script arg (rc=$DIR_RC, want 1 + 'cannot read file')"
    echo "$DIR_OUT" | head -3
fi

# [78] spawn with multiple args (0.13.0).
echo "[78] Spawn With Multiple Args"
SP_OUTPUT=$(./eigenscript ../tests/test_spawn_args.eigs 2>&1); SP_OUTPUT_RC=$?
if rc_ok "$SP_OUTPUT_RC" "$SP_OUTPUT" && echo "$SP_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all spawn-args checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: spawn-args tests"
    echo "$SP_OUTPUT" | grep -iE "MISMATCH|FAIL|error" | head -5
fi
echo ""

# [77] Non-blocking channel recv (0.13.0).
echo "[77] Non-blocking Channel Recv"
CNB_OUTPUT=$(./eigenscript ../tests/test_channel_nb.eigs 2>&1); CNB_OUTPUT_RC=$?
if rc_ok "$CNB_OUTPUT_RC" "$CNB_OUTPUT" && echo "$CNB_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all channel-nb checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: channel-nb tests"
    echo "$CNB_OUTPUT" | grep -iE "MISMATCH|FAIL|error" | head -5
fi
echo ""

# [76] Slicing (0.13.0).
echo "[76] Slicing"
SL_OUTPUT=$(./eigenscript ../tests/test_slicing.eigs 2>&1); SL_OUTPUT_RC=$?
if rc_ok "$SL_OUTPUT_RC" "$SL_OUTPUT" && echo "$SL_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all slicing checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: slicing tests"
    echo "$SL_OUTPUT" | grep -iE "MISMATCH|FAIL|error" | head -5
fi
echo ""

# [74] Destructuring assignment (0.13.0).
echo "[74] Destructuring"
DS_OUTPUT=$(./eigenscript ../tests/test_destructuring.eigs 2>&1); DS_OUTPUT_RC=$?
if rc_ok "$DS_OUTPUT_RC" "$DS_OUTPUT" && echo "$DS_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all destructuring checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: destructuring tests"
    echo "$DS_OUTPUT" | grep -iE "MISMATCH|FAIL|error" | head -5
fi
echo ""

# [73] Negative indexing (0.13.0).
echo "[73] Negative Indexing"
NI_OUTPUT=$(./eigenscript ../tests/test_negative_index.eigs 2>&1); NI_OUTPUT_RC=$?
if rc_ok "$NI_OUTPUT_RC" "$NI_OUTPUT" && echo "$NI_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all negative-index checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: negative-index tests"
    echo "$NI_OUTPUT" | grep -iE "MISMATCH|FAIL|error" | head -5
fi
echo ""

# [72] Default parameter values (0.13.0).
echo "[72] Default Parameters"
DP_OUTPUT=$(./eigenscript ../tests/test_default_params.eigs 2>&1); DP_OUTPUT_RC=$?
if rc_ok "$DP_OUTPUT_RC" "$DP_OUTPUT" && echo "$DP_OUTPUT" | grep -q "All tests passed"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: all default-param checks"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: default-param tests"
    echo "$DP_OUTPUT" | grep -iE "MISMATCH|FAIL|error" | head -5
fi
echo ""

# [71] Module-chunk teardown with promoted slots. Top-level `unobserved`
# blocks promote non-escaping names to module-chunk local slots without a
# local_names array; freeing the script chunk used to segfault at exit
# (after correct output — so this check must verify the exit code, which
# most suite checks don't).
echo "[71] Module Promotion Teardown"
MP_OUTPUT=$(./eigenscript ../tests/test_module_promotion_exit.eigs 2>&1)
MP_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$MP_RC" = "0" ] && [ "$MP_OUTPUT" = "ok" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: promoted-slot module chunk frees cleanly (rc=0)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: module promotion teardown (rc=$MP_RC out='$MP_OUTPUT')"
fi
echo ""

# [69] ASan leak guard for the builtin-return ref protocol (regression of 2f1e993).
# Skips cleanly if ASan unavailable, so this is safe on CI runners without it.
echo "[69] Leak Guard (ASan, builtin ref protocol)"
LG_OUTPUT=$(CHILD_TALLY="Leak Guard" bash "$TESTS_DIR/test_leak_guard.sh" 2>&1)
child_counts LG "$LG_OUTPUT"
TOTAL=$((TOTAL + LG_PASS + LG_FAIL))
PASS=$((PASS + LG_PASS))
FAIL=$((FAIL + LG_FAIL))
if [ "$LG_FAIL" -eq 0 ] && echo "$LG_OUTPUT" | grep -q "AddressSanitizer not available"; then
    section_skip "AddressSanitizer not available — leak guard skipped"
elif [ "$LG_FAIL" -gt 0 ]; then
    echo "  FAIL: $LG_FAIL leak-guard check(s) failed"
    child_failures "$LG_OUTPUT" | head -5
else
    echo "  PASS: all $LG_PASS leak-guard checks"
    echo "$LG_OUTPUT" | grep '^  SKIP:' || true
fi
echo ""

# [80] Formatter (--fmt) — exercises fmt.c, which had zero suite coverage.
# CI-only for .eigs edits (#1349): it round-trips every tests/, lib/ and
# examples/ program, but `make test-changed` selects it for none of them except
# examples/hello.eigs, which it names; two critics could not make it red from
# such an edit.
echo "[80] Formatter"
FMT_OUTPUT=$(CHILD_TALLY=Results bash "$TESTS_DIR/test_fmt.sh" </dev/null 2>&1)
child_counts FMT "$FMT_OUTPUT"
TOTAL=$((TOTAL + FMT_PASS + FMT_FAIL))
PASS=$((PASS + FMT_PASS))
FAIL=$((FAIL + FMT_FAIL))
if [ "$FMT_FAIL" -gt 0 ]; then
    echo "  FAIL: $FMT_FAIL formatter check(s) failed"
    # A summary without the child's context hid archive/build failures in CI.
    # Print both ends and count exactly how much was elided.
    FMT_LINES=$(printf '%s\n' "$FMT_OUTPUT" | wc -l | tr -d ' ')
    if [ "$FMT_LINES" -le 80 ]; then
        printf '%s\n' "$FMT_OUTPUT"
    else
        printf '%s\n' "$FMT_OUTPUT" | head -40
        echo "  ... $((FMT_LINES - 80)) formatter output line(s) elided ..."
        printf '%s\n' "$FMT_OUTPUT" | tail -40
    fi
else
    echo "  PASS: all $FMT_PASS formatter checks"
fi
echo ""

# [80b] Bundled editor grammars (#1233 numbers, #1234 report/report_value,
# #1241 escaped f-string braces), checked by the real engines: Vim's syntax
# engine and VS Code's TextMate engine. Each half declines by name when its
# engine is absent (the TextMate half needs vscode-textmate + vscode-oniguruma,
# see the script). Every declined half is counted through section_skip with its
# own reason, whether or not the other half ran. CI runs the Vim half only
# where vim is on PATH (the macOS lane) and no lane installs the TextMate
# engine, so CI does not check the VS Code grammar.
echo "[80b] Editor Grammars (#1233/#1234/#1241)"
EG_OUTPUT=$(CHILD_TALLY=GRAMMARS bash "$TESTS_DIR/test_editor_grammars.sh" </dev/null 2>&1); EG_RC=$?
child_counts EG "$EG_OUTPUT"
EG_SKIP=$(grep -c "^  SKIP:" <<< "$EG_OUTPUT" || true)
if [ "$EG_RC" -eq 0 ] && [ "$EG_FAIL" -eq 0 ] && [ $((EG_PASS + EG_SKIP)) -gt 0 ]; then
    TOTAL=$((TOTAL + EG_PASS))
    PASS=$((PASS + EG_PASS))
    grep -v "^  SKIP:" <<< "$EG_OUTPUT" || true
    EG_SKIPS=$(grep "^  SKIP:" <<< "$EG_OUTPUT" || true)
    while IFS= read -r eg_line; do
        [ -n "$eg_line" ] || continue
        section_skip "editor grammars: ${eg_line#  SKIP: }"
    done <<< "$EG_SKIPS"
else
    if [ "$EG_FAIL" -eq 0 ]; then EG_FAIL=1; fi
    TOTAL=$((TOTAL + EG_PASS + EG_FAIL))
    PASS=$((PASS + EG_PASS))
    FAIL=$((FAIL + EG_FAIL))
    echo "  FAIL: editor grammars (rc=$EG_RC)"
    printf '%s\n' "$EG_OUTPUT" | head -20
fi
echo ""

# [81] Linter (--lint) — exercises lint.c, which had zero suite coverage.
echo "[81] Linter (test_lint.sh, counted dynamically)"
LINT_OUTPUT=$(CHILD_TALLY=Results bash "$TESTS_DIR/test_lint.sh" </dev/null 2>&1)
child_counts LINT "$LINT_OUTPUT"
TOTAL=$((TOTAL + LINT_PASS + LINT_FAIL))
PASS=$((PASS + LINT_PASS))
FAIL=$((FAIL + LINT_FAIL))
if [ "$LINT_FAIL" -gt 0 ]; then
    echo "  FAIL: $LINT_FAIL linter check(s) failed"
    printf '%s\n' "$LINT_OUTPUT" | eigs_failure_output
else
    echo "  PASS: all $LINT_PASS linter checks"
fi
echo ""

# [81u] Lint diagnostic writers (#1048). Every message store and every
# --lint --json emitter in src/ goes through eigs_utf8_sanitize or
# lint_json_escape, and eigenlsp's JSON strings through json_escape_to
# (#1336). The mid-character cut itself is in tests/test_lint.sh.
echo "[81u] lint diagnostic UTF-8 gate (#1048)"
TOTAL=$((TOTAL + 1))
UTF8_OUT=$(bash "$TESTS_DIR/../tools/lint_diag_writers.sh" 2>&1); UTF8_RC=$?
if [ "$UTF8_RC" -eq 0 ] && grep -qE '^lint-diag-writers: OK examined=[1-9]' <<<"$UTF8_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: lint diagnostic writers stay on the UTF-8 chokepoints"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: a lint diagnostic writer bypasses the UTF-8 chokepoint"
    printf '%s\n' "$UTF8_OUT"
fi
echo ""

# [81b] Test runner (--test) + exe_path builtin — runs test_*.eigs files
# in their own processes and reports pass/fail (human + --json).
echo "[81b] Test runner (--test)"
TRUN_OUTPUT=$(CHILD_TALLY=Results bash "$TESTS_DIR/test_test_runner.sh" </dev/null 2>&1)
child_counts TRUN "$TRUN_OUTPUT"
TOTAL=$((TOTAL + TRUN_PASS + TRUN_FAIL))
PASS=$((PASS + TRUN_PASS))
FAIL=$((FAIL + TRUN_FAIL))
if [ "$TRUN_FAIL" -gt 0 ]; then
    echo "  FAIL: $TRUN_FAIL test-runner check(s) failed"
    child_failures "$TRUN_OUTPUT" | head -5
else
    echo "  PASS: all $TRUN_PASS test-runner checks"
fi
echo ""

# [81c] Executable-relative imports survive relative/absolute/PATH/symlink launches.
echo "[81c] Executable path and import anchors"
EXEPATH_OUTPUT=$(python3 "$TESTS_DIR/test_exe_path.py" </dev/null 2>&1); EXEPATH_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$EXEPATH_RC" "$EXEPATH_OUTPUT" && echo "$EXEPATH_OUTPUT" | grep -q '^EXE PATH: 5 passed, 0 failed$'; then
    PASS=$((PASS + 1))
    echo "  PASS: all executable-path launch forms"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: executable-path tests (rc=$EXEPATH_RC)"
    echo "$EXEPATH_OUTPUT"
fi
echo ""

# [82] JIT fast paths — checksummed correctness for the fused opcodes,
# inline ICs, iter/native-call helpers, and OSR that only fire on hot
# benchmark-shaped code. Runs with EIGS_JIT_STATS so we can also assert
# (on x86-64) that thunks really compiled — a regression that quietly
# disables the JIT must not let this section pass interpreted.
echo "[82] JIT Fast Paths (checks + thunk gate + hot-dump gate)"
JTAPE_OUTPUT=$(bash "$TESTS_DIR/../tools/jit_tape_diff.sh" 2>&1); JTAPE_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$JTAPE_RC" "$JTAPE_OUTPUT" && echo "$JTAPE_OUTPUT" | grep -qE '^jit_tape_diff: OK \([1-9][0-9]* programs'; then
    PASS=$((PASS + 1))
    echo "  PASS: JIT and OSR trace tapes match the interpreter corpus"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: JIT trace-tape differential (rc=$JTAPE_RC)"
    printf '%s\n' "$JTAPE_OUTPUT"
fi
JPATH_OUTPUT=$(EIGS_JIT_STATS=1 ./eigenscript ../tests/test_jit_paths.eigs </dev/null 2>&1); JPATH_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$JPATH_RC" "$JPATH_OUTPUT" && echo "$JPATH_OUTPUT" | grep -q "All tests passed"; then
    PASS=$((PASS + 1))
    echo "  PASS: all JIT fast-path checks"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: JIT fast-path tests (rc=$JPATH_RC)"
    echo "$JPATH_OUTPUT" | grep -iE "FAIL|error" | head -5
fi
TOTAL=$((TOTAL + 1))
# macos-x86_64 now ships with the JIT enabled via the Mach-O TLV-aware
# prologue (the dict-field inline cache stays off — slow-path helper
# runs instead — but every other fast path emits). Same thunk-gate as
# Linux x86_64.
if [ "$JIT_BACKEND" = jit-backend=x86-64 ]; then
    if echo "$JPATH_OUTPUT" | grep -qE "\[jit\] scanned=[0-9]+ compiled=[1-9]"; then
        PASS=$((PASS + 1))
        echo "  PASS: JIT thunks compiled (fast paths ran native)"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: no JIT thunks compiled — fast paths ran interpreted"
    fi
else
    PASS=$((PASS + 1))
    echo "  SKIP: thunk gate (JIT not built or not supported on this platform)"
fi
TOTAL=$((TOTAL + 1))
# EIGS_JIT_HOT gate. The hotness dump reads the chunk registry, which
# teardown EMPTIES before it runs: main drops the global env (freeing
# every chunk, each one unregistering) and only then detaches the
# thread. From 0.11.8 (chunk refcounting, 2026-06-10) until the
# unregister-time row snapshot was added, the dump therefore printed
# NOTHING in every normal run -- three months of a diagnostic silently
# measuring nothing while the JIT track needed exactly that number.
# Assert real rows, not just a header: a data row AND a nonzero
# executed-bytes total.
if [ "$JIT_BACKEND" = jit-backend=x86-64 ]; then
    JHOT_OUTPUT=$(EIGS_JIT_HOT=1 ./eigenscript ../tests/test_jit_paths.eigs </dev/null 2>&1 >/dev/null)
    JHOT_RC=$?
    JHOT_BYTES=$(echo "$JHOT_OUTPUT" | sed -n 's/.*bytes native: [0-9]* \/ total: \([0-9]*\).*/\1/p' | head -1)
    if rc_ok "$JHOT_RC" "$JHOT_OUTPUT" && echo "$JHOT_OUTPUT" | grep -q "=== Hot chunks" &&
       echo "$JHOT_OUTPUT" | grep -qE '[0-9]+  (yes |no  |full|\?   ) +[0-9.]+%' &&
       [ -n "$JHOT_BYTES" ] && [ "$JHOT_BYTES" -gt 0 ]; then
        PASS=$((PASS + 1))
        echo "  PASS: EIGS_JIT_HOT dumped hot-chunk rows (total bytes=$JHOT_BYTES)"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: EIGS_JIT_HOT printed no hot-chunk rows -- the hotness registry is empty at dump time"
    fi

    # #1179: frame entries alone are not executed-byte weight.  This fixture
    # enters its sole chunk once and executes its loop through an OSR thunk.
    # Derive the oracle from the row using the documented weighting rule:
    # entries*advance + back_edges*osr_advance, over
    # (entries+back_edges)*code_len.  Restoring exec_count-only weighting
    # makes the reported byte totals disagree and turns this row red.
    TOTAL=$((TOTAL + 1))
    JHOT_OSR_OUTPUT=$(EIGS_JIT_HOT=1 ./eigenscript ../tests/test_jit_hot_osr.eigs </dev/null 2>&1 >/dev/null)
    JHOT_OSR_RC=$?
    JHOT_OSR_EXPECTED=$(LC_ALL=C awk '
        $1 == "<module>" {
            n++
            if ($2 != 1 || $8 <= 0 || $9 != "yes" || $10 <= 0 || $6 <= 0) bad=1
            native = ($2 * ($5 == "RET" ? $6 : $5)) + ($8 * $10)
            total = ($2 + $8) * $6
        }
        END {
            if (n == 1 && !bad) printf "%.0f %.0f\n", native, total
        }' <<< "$JHOT_OSR_OUTPUT")
    JHOT_OSR_ACTUAL=$(sed -n \
        's/.*bytes native: \([0-9]*\) \/ total: \([0-9]*\).*/\1 \2/p' \
        <<< "$JHOT_OSR_OUTPUT")
    JHOT_OSR_SHARE=$(sed -n \
        's/.*(all [0-9][0-9]* chunks): \([0-9][0-9]*\.[0-9]%\).*/\1/p' \
        <<< "$JHOT_OSR_OUTPUT")
    JHOT_OSR_EXPECTED_SHARE=$(LC_ALL=C awk 'NF == 2 && $2 > 0 { printf "%.1f%%", 100 * $1 / $2 }' \
        <<< "$JHOT_OSR_EXPECTED")
    if [ "$JHOT_OSR_RC" -eq 0 ] && rc_ok "$JHOT_OSR_RC" "$JHOT_OSR_OUTPUT" && [ -n "$JHOT_OSR_EXPECTED" ] &&
       [ "$JHOT_OSR_ACTUAL" = "$JHOT_OSR_EXPECTED" ] &&
       [ "$JHOT_OSR_SHARE" = "$JHOT_OSR_EXPECTED_SHARE" ]; then
        PASS=$((PASS + 1))
        echo "  PASS: EIGS_JIT_HOT weights OSR back-edges ($JHOT_OSR_ACTUAL bytes, $JHOT_OSR_SHARE native)"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: EIGS_JIT_HOT OSR weighting (rc=$JHOT_OSR_RC): expected '$JHOT_OSR_EXPECTED' and '$JHOT_OSR_EXPECTED_SHARE', reported '$JHOT_OSR_ACTUAL' and '$JHOT_OSR_SHARE'"
        echo "$JHOT_OSR_OUTPUT"
    fi
else
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  SKIP: EIGS_JIT_HOT gate (JIT not built or not supported on this platform)"
    PASS=$((PASS + 1))
    echo "  SKIP: EIGS_JIT_HOT OSR weighting gate (JIT not built or not supported on this platform)"
fi
TOTAL=$((TOTAL + 1))
# A one-page cache deterministically exhausts on this corpus.  Space rejection
# is not an unsupported-bytecode verdict: every rejected hot row must say
# "full", and those rows must not enter the stop-opcode histogram.
if [ "$JIT_BACKEND" = jit-backend=x86-64 ]; then
    JFULL_OUTPUT=$(EIGS_JIT_CACHE_PAGES=1 EIGS_JIT_STATS=1 EIGS_JIT_STOPS=1 EIGS_JIT_HOT=1 \
        ./eigenscript ../tests/test_jit_paths.eigs </dev/null 2>&1 >/dev/null)
    JFULL_RC=$?
    JFULL_SCANNED=$(sed -n 's/.*scanned=\([0-9][0-9]*\).*/\1/p' <<< "$JFULL_OUTPUT")
    JFULL_REJECTS=$(sed -n 's/.*cache_full_rejects=\([0-9][0-9]*\).*/\1/p' <<< "$JFULL_OUTPUT")
    JFULL_COMPILED=$(sed -n 's/^compiled: *\([0-9][0-9]*\).*/\1/p' <<< "$JFULL_OUTPUT")
    JFULL_BAILOUTS=$(sed -n 's/^total bailouts: *\([0-9][0-9]*\).*/\1/p' <<< "$JFULL_OUTPUT")
    JFULL_ROWS=$(awk '
        $3 == "full" { n++ }
        $2 ~ /^[0-9]+$/ { n += $15 + 0 }
        END { print n + 0 }
    ' <<< "$JFULL_OUTPUT")
    if rc_ok "$JFULL_RC" "$JFULL_OUTPUT" && [ -n "$JFULL_SCANNED" ] && [ -n "$JFULL_REJECTS" ] &&
       [ -n "$JFULL_COMPILED" ] && [ -n "$JFULL_BAILOUTS" ] &&
       [ "$JFULL_REJECTS" -gt 0 ] && [ "$JFULL_ROWS" -eq "$JFULL_REJECTS" ] &&
       [ $((JFULL_COMPILED + JFULL_BAILOUTS)) -eq $((JFULL_SCANNED - JFULL_REJECTS)) ]; then
        PASS=$((PASS + 1))
        echo "  PASS: cache-full chunks are distinct and absent from stop histogram (rejected=$JFULL_REJECTS)"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: cache-full JIT diagnostics disagree (scanned=${JFULL_SCANNED:-?} rejected=${JFULL_REJECTS:-?} full_rows=${JFULL_ROWS:-?} histogram=$((${JFULL_COMPILED:-0} + ${JFULL_BAILOUTS:-0})))"
    fi
else
    PASS=$((PASS + 1))
    echo "  SKIP: cache-full JIT diagnostic gate (JIT not built or not supported on this platform)"
fi
echo ""

# [83] Walker capture matrix — closure capture of names reachable only
# through each AST node kind (the issue-#156 bug class: a pre-pass walker
# that doesn't know a node silently breaks capture).
echo "[83] Walker Capture Matrix"
check_eigs_suite "all walker-matrix capture checks" test_walker_matrix.eigs "All tests passed"

# [84] Builtin direct-vs-indirect — builtins shadowed by compiler
# lowerings (dispatch → OP_DISPATCH) and bench-only buffer builtins;
# asserts the C fallback agrees with the lowered opcode.
echo "[84] Builtin Direct-vs-Indirect"
# #1361 EIGS_STRICT=0: pins buf_len of a non-buffer answering 0 (row "buf_len on non-buffer").
suite_program_run test_builtin_indirect.eigs check_eigs_suite "all builtin direct/indirect checks" test_builtin_indirect.eigs "All tests passed"

# [85] Reinstated suites — these .eigs files existed but were never
# referenced by this runner, so editing them did nothing. Each runs as
# one suite-level check: exit 0 + its own pass marker.
echo "[85] Reinstated Suites"
check_eigs_suite "break scope" test_break_scope.eigs "break scope: all passed"
check_eigs_suite "control flow interactions" test_control_flow_interactions.eigs "control flow interactions: all passed"
check_eigs_suite "copy_into negative offset" test_copy_into_neg.eigs "PASS: copy_into negative offset"
check_eigs_suite "deep nesting" test_deep_nest.eigs "PASS: deep nesting no crash"
check_eigs_suite "error propagation" test_error_propagation.eigs "error propagation: all passed"
check_eigs_suite "handle forge" test_handle_forge.eigs "PASS: handle table"
check_eigs_suite "byte<->value builtins (str_from_bytes / f64 bytes)" test_byte_value_builtins.eigs "All tests passed"
check_eigs_suite "write_bytes (binary append/truncate)" test_write_bytes.eigs "All tests passed"
# #1361 EIGS_STRICT=0: pins is_dir/is_file of a non-string answering 0.
suite_program_run test_file_rename.eigs check_eigs_suite "rename / remove_file / is_dir / is_file (atomic swap, delete, dir + regular-file probes)" test_file_rename.eigs "All tests passed"

# #1061 -- the last fail-soft numeric context: a non-number stored into a
# buffer element was silently DROPPED (old element kept, rc 0). Now it raises
# on every store shape (opcode path, JIT helper, buf_set, buf_from_list).
check_eigs_suite "buffer element store rejects non-numbers (#1061)" test_buffer_store_type.eigs "All tests passed"

# #1069 -- copy_into returned null silently on every failure (incl. the doc's
# own argument order); loud now, and a buffer destination is supported.
check_eigs_suite "copy_into: loud failures, buffer destination (#1069)" test_copy_into_buffer.eigs "All tests passed"

# #1070 -- file_exists was an fopen probe that BLOCKED on a reader-less fifo;
# a stat probe now. Child script (needs mkfifo), PASS:/FAIL: lines.
echo "[105c] file_exists does not block on a fifo (#1070)"
FE_OUTPUT=$(CHILD_TALLY=FIFO bash "$TESTS_DIR/test_file_exists_fifo.sh" 2>&1); FE_RC=$?
child_counts FE "$FE_OUTPUT"
[ "$FE_RC" -ne 0 ] && [ "$FE_FAIL" -eq 0 ] && FE_FAIL=1
TOTAL=$((TOTAL + FE_PASS + FE_FAIL)); PASS=$((PASS + FE_PASS)); FAIL=$((FAIL + FE_FAIL))
if [ "$FE_FAIL" -gt 0 ]; then echo "  FAIL: file_exists fifo probe"; child_failures "$FE_OUTPUT" | head -3; else echo "  PASS: file_exists fifo probe (stat, never blocks)"; fi
echo ""

# #1059 -- `observe of <unbound>` was the one read-shaped form that tolerated
# an unbound operand (silent no-observation tuple); now it dies like any read.
check_eigs_suite "observe of an unbound name dies (#1059)" test_observe_unbound.eigs "All tests passed"
check_eigs_suite "vm_run_bytecode + sandbox (self-hosting bridge)" test_vm_run_bytecode.eigs "All tests passed"
# Memory-safety gate: an assembled chunk that passes chunk_verify must not be
# able to underflow the operand stack (the fast paths index the stack directly)
# or the frame's env chain. Runs the whole opcode space as minimal chunks —
# reaching the summary IS the assertion, and under ASan a stray read is a
# nonzero exit.
check_eigs_suite "assembled-chunk stack/env underflow (verifier pass 4)" test_chunk_verify_stack.eigs "All tests passed"
# DoS gate (#940): an assembled bare JUMP_BACK owes nobody a cap check, so the
# sandbox loop budget trips at the back edge itself. Pre-fix this file never
# terminates — what fails it without the fix is the EIGS_TEST_TIMEOUT runaway
# guard (rc=124), not an assertion.
check_eigs_suite "sandbox back-edge loop cap (assembled bare JUMP_BACK)" test_sandbox_backedge_cap.eigs "All tests passed"
check_eigs_suite "sandbox fail-closed allowlist (no host-global escape)" test_sandbox_allow.eigs "SANDBOX_ALLOW_OK"
check_eigs_suite "JIT and/or heap-operand decref (no per-iteration leak)" test_jit_andor_leak.eigs "jit-and-or-ok"
# #1361 EIGS_STRICT=0: pins json_path walking a malformed document leniently (JH rows, e.g. JH81).
suite_program_run test_json_hard.eigs check_eigs_suite "json hard" test_json_hard.eigs "json hard: all passed"
check_eigs_suite "json roundtrip" test_json_roundtrip.eigs "json roundtrip: all passed"
check_eigs_suite "json.json_merge flat object merge (#1248)" test_json_merge.eigs "JSON_MERGE_ALL_PASS"
check_eigs_suite "json.json_pretty leaves string tokens intact (#1249)" test_json_pretty.eigs "JSON_PRETTY_ALL_PASS"
check_eigs_suite "observer interactions" test_observer_interactions.eigs "observer interactions: all passed"
check_eigs_suite "osr observe-assign (#231)" test_osr_observe_assign.eigs "osr observe-assign: all passed"
check_eigs_suite "scope semantics" test_scope_semantics.eigs "scope semantics: all passed"
check_eigs_suite "soft keyword idents" test_soft_keyword_idents.eigs "soft keyword idents: all passed"
check_eigs_suite "split empty" test_split_empty.eigs "split empty: all passed"
check_eigs_suite "split hard" test_split_hard.eigs "split hard: all passed"
check_eigs_suite "tensor overflow guard" test_tensor_overflow.eigs "PASS: tensor overflow guard"
check_eigs_suite "flat-buffer tensors" test_flat_buffer_tensor.eigs "PASS: flat-buffer tensors"
# #745: tiled matmul (k > 32) and multi-row softmax kernel coverage.
# #932: a 65x65 by 65x67 matmul so the i and j tile bounds run multi-tile with
# a partial remainder in every dimension, not only their single-tile path.
check_eigs_suite "tiled tensor kernels (#745, #932)" test_tensor_kernel_tiling.eigs "TENSOR_KERNEL_TILING_OK"
# #973: the flat-buffer surface the autograd tape runs on — matmul_at/matmul_bt
# byte-identical to matmul of the transposed list operand, scatter_add vs the
# list loop (and gather's dual), the buffer elementwise/softmax/leaky_relu/mean
# paths vs the list path, numerical_grad on a buffer parameter; loud raises.
# R2.2: elementwise divide-by-zero is IEEE; N13 buffer scalar reads still refuse non-finite cells.
suite_program_run test_tensor_buffer_ops.eigs check_eigs_suite "flat-buffer tensor ops for autograd: matmul_at/bt, scatter_add, buffer paths (#973)" \
    test_tensor_buffer_ops.eigs "All tests passed."
# #973/#1408: every vjp rule vs numerical_grad (1e-4 relative + 1e-6
# absolute), MLP and causal self-attention training, and the Tidepool DQN shape.
check_eigs_suite "lib/autograd: vjp gradchecks, MLP and causal attention train, DQN shape (#973, #1408)" \
    test_autograd.eigs "All tests passed."
# #597: vectorized buffer kernels (buf_mix/buf_scale_range/buf_fill/buf_peak/
# buf_dot + buf_copy loud bounds) — correctness, raise-on-bad-window, and the
# differential leg (builtin exactly equals the interpreted per-sample loop on
# seeded pseudo-random buffers).
check_eigs_suite "vectorized buffer kernels (#597)" test_buf_vectorized.eigs "BUF_VEC_OK"
# #602: PCM16LE codec kernels (buf_from_pcm16le/buf_to_pcm16le/
# buf_deinterleave) — correctness, loud bounds, and the differential leg
# (builtin exactly equals DeslanStudio wavio's interpreted decode/encode/
# split loops on seeded pseudo-random data, incl. round-trip parity).
check_eigs_suite "PCM16LE codec kernels (#602)" test_pcm_codec.eigs "PCM_CODEC_OK"
# #603: linear resample kernel — correctness across shapes, loud bounds,
# and the differential leg (builtin exactly equals DeslanStudio's
# interpreted ab_resample_linear inner loop, incl. dst 1 / n 1 edges).
check_eigs_suite "linear resample kernel (#603)" test_buf_resample.eigs "BUF_RESAMPLE_OK"
check_eigs_suite "lab" test_lab.eigs "All tests passed."
check_eigs_suite "data" test_data.eigs "All tests passed."
check_eigs_suite "experiment" test_experiment.eigs "All tests passed."
check_eigs_suite "numerics" test_numerics.eigs "All tests passed."
check_eigs_suite "optimize" test_optimize.eigs "All tests passed."
check_eigs_suite "simulation" test_simulation.eigs "All tests passed."
check_eigs_suite "linalg" test_linalg.eigs "All tests passed."
check_eigs_suite "complex" test_complex.eigs "All tests passed."
check_eigs_suite "probability" test_probability.eigs "All tests passed."
check_eigs_suite "biology" test_biology.eigs "All tests passed."
check_eigs_suite "calculus" test_calculus.eigs "All tests passed."
check_eigs_suite "chemistry" test_chemistry.eigs "All tests passed."
check_eigs_suite "earth science" test_earth_science.eigs "All tests passed."
check_eigs_suite "engineering" test_engineering.eigs "All tests passed."
check_eigs_suite "geometry" test_geometry.eigs "All tests passed."
check_eigs_suite "physics" test_physics.eigs "All tests passed."
echo ""

# Observer state is part of binding identity: a parked/recycled call env must
# reset Env::obs, or a windowed predicate on an observed local reads the prior
# invocation's trajectory (vm_park_call_env). Guards both the drift and that a
# full-window single call still converges on the reused env.
echo "[Observer] Parked call-env observer reset"
check_eigs_suite "observer park-env reset" test_observer_park.eigs "OBS_PARK_OK"

# R3.1: numeric value/displacement/relative-step settledness, including
# first-sample nulls and the continuous how formula.
check_eigs_suite "observer coherence (#412)" test_observer_coherence.eigs "All tests passed"

# #861 / R2.2: infinite runaway values cannot certify rest, while a finite
# 1e308 constant converges. Keep the original runaway/decay/control scenarios.
check_eigs_suite "observer saturation ceiling (#861)" test_observer_saturation.eigs "OBSERVER_SATURATION_ALL_PASS"
check_eigs_suite "sandbox: bare predicate cannot read the host tracker (#1026)" test_sandbox_predicate_isolation.eigs "SANDBOX_PRED_ISOLATION_ALL_PASS"
check_eigs_suite "worker-compiled chunk escaping through a channel outlives the worker intern table (#1065)" test_worker_intern_escape.eigs "WORKER_INTERN_ESCAPE_ALL_PASS"
check_eigs_suite "descriptor read of an unrecorded host observer binding raises (#1027)" test_desc_unrecorded_read.eigs "DESC_UNRECORDED_ALL_PASS"
# #971 item 3: underflow-to-zero is flagged, and ONLY for * and / — reaching
# zero by +/- is exact cancellation, which the file's controls pin.
check_eigs_suite "math underflow flag (#971)" test_math_underflow.eigs "MATH_UNDERFLOW_ALL_PASS"

# #861 / R3.1: the convergence predicates scored against an external oracle
# of 27 analytic trajectories. Both numeric report surfaces now use STD/D1/D2;
# the test pins their full verdicts as well as their convergence scores.
# The historical entropy route scored 19/27; it is no longer this test's
# numeric signal. Any future movement requires a measured semantic change.
check_eigs_suite "convergence oracle baseline (#861)" test_convergence_oracle.eigs "CONVERGENCE_ORACLE_BASELINE_HELD"

# #571: the entropy walk is visited-once — cyclic/shared container graphs
# complete (two back-edges used to be ~2^32 subtree walks). Since #685 the
# walk stops at a reference, so cycles and DAG sharing cannot be traversed
# twice because they are not traversed at all — these cases pin that they
# stay well-defined now that #571's visited set is gone.
check_eigs_suite "cyclic/shared structure stays defined without a visited set (#685)" test_entropy_cycles.eigs "ENTROPY_CYCLES_OK"
echo ""

# #366: frameless leaf-accessor call fast path — results, borrows from
# temporary args, redefinition, lambdas, and non-qualifying fallbacks must
# match the generic CALL path exactly (vm_leaf_accessor_exec bails to the
# generic path on any surprise, so error/traceback parity is by design).
echo "[Calls] Leaf-accessor fast path"
check_eigs_suite "leaf-accessor calls" test_leaf_call.eigs "LEAF_CALL_OK"
echo ""

# [87] Closure-cycle shapes — every env<->fn and value cycle computes
# correctly and the cycle collector reclaims it (docs/CLOSURE_CYCLE_GC.md).
echo "[87] Closure Cycle Shapes"
# STRICT exit gate (no rc_ok leak tolerance): the cycle collector must
# keep every shape in this file ASan-clean. A LeakSanitizer exit here is
# a collector regression, not a tolerated known leak. rc 0 alone did not
# prove "clean": a recoverable UBSan report exits 0 (#2306), so the output
# must also classify as carrying no sanitizer report at all.
TOTAL=$((TOTAL + 1))
CC_OUTPUT=$(./eigenscript ../tests/test_closure_cycles.eigs </dev/null 2>&1); CC_OUTPUT_RC=$?
lsan_classify "$CC_OUTPUT"; CC_SAN=$?
if [ "$CC_SAN" -eq 2 ] && [ "$CC_OUTPUT_RC" = "0" ] && echo "$CC_OUTPUT" | grep -q "All tests passed"; then
    PASS=$((PASS + 1))
    echo "  PASS: all closure-cycle checks (leak-clean)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: closure-cycle checks (rc=$CC_OUTPUT_RC, sanitizer=$(lsan_classify_name "$CC_OUTPUT") — must be leak-clean and report-free)"
    echo "$CC_OUTPUT" | grep -iE "FAIL|LeakSanitizer|runtime error|assert|error" | head -5
fi
echo ""

# [88] LSP behavioral tests — drive src/eigenlsp over real JSON-RPC and
# assert initialize/diagnostics/completion/hover/definition/references/
# shutdown. Missing python3 or eigenlsp is a local-only skip (#2314).
echo "[88] LSP Behavioral"
LSP_OUTPUT=$(CHILD_TALLY=Results bash "$TESTS_DIR/test_lsp.sh" 2>&1)
# Surface the freshness gate's rebuild notice even on a green run — a
# silently rebuilt binary is the thing that made this section untrustworthy.
echo "$LSP_OUTPUT" | grep "NOTE:.*rebuilding" || true
child_counts LSP "$LSP_OUTPUT"
if [ "$((LSP_PASS + LSP_FAIL))" -eq 0 ] && echo "$LSP_OUTPUT" | grep -q "^  SKIP:"; then
    lsp_skip_line=$(echo "$LSP_OUTPUT" | grep "SKIP:" | head -1)
    section_skip "$lsp_skip_line"
else
    TOTAL=$((TOTAL + LSP_PASS + LSP_FAIL))
    PASS=$((PASS + LSP_PASS))
    FAIL=$((FAIL + LSP_FAIL))
    if [ "$LSP_FAIL" -gt 0 ]; then
        echo "  FAIL: $LSP_FAIL LSP check(s) failed"
        child_failures "$LSP_OUTPUT" | head -5
    else
        echo "  PASS: all $LSP_PASS LSP checks"
    fi
fi
echo ""

# [126] DAP behavioral tests (#539 v3) — drive src/eigsdap over the real
# Content-Length-framed Debug Adapter Protocol against a tape recorded
# by this suite's eigenscript binary: initialize capabilities
# (supportsStepBack), launch + the #411 version refusal, breakpoint
# verification against L records, stack frames from the v2 scope chain,
# variables with trajectory child nodes, evaluate, stepBack and
# reverseContinue. Skips cleanly without python3 or the eigsdap build.
echo "[126] DAP Behavioral"
DAPT_OUTPUT=$(CHILD_TALLY=DAP bash "$TESTS_DIR/test_dap.sh" 2>&1)
# See section [88]: surface the freshness gate's rebuild notice on green runs.
echo "$DAPT_OUTPUT" | grep "NOTE:.*rebuilding" || true
child_counts DAPT "$DAPT_OUTPUT"
if [ "$((DAPT_PASS + DAPT_FAIL))" -eq 0 ] && echo "$DAPT_OUTPUT" | grep -q "^  SKIP:"; then
    dapt_skip_line=$(echo "$DAPT_OUTPUT" | grep "SKIP:" | head -1)
    section_skip "$dapt_skip_line"
else
    TOTAL=$((TOTAL + DAPT_PASS + DAPT_FAIL))
    PASS=$((PASS + DAPT_PASS))
    FAIL=$((FAIL + DAPT_FAIL))
    if [ "$DAPT_FAIL" -gt 0 ]; then
        echo "  FAIL: $DAPT_FAIL DAP check(s) failed"
        child_failures "$DAPT_OUTPUT" | head -5
    else
        echo "  PASS: all $DAPT_PASS DAP checks"
    fi
fi
echo ""

# [127] #708: function-valued bindings are opaque to the observer —
# report/report_value/predicates/observe answer "opaque"/false instead of
# a confident "equilibrium" that can never move; numeric bindings and
# containers holding functions are pinned unchanged.
echo "[127] Observer Opaque Fn Bindings"
check_eigs_suite "all opaque-classification checks" test_opaque_fn.eigs "All tests passed"
echo ""

# [128] #711: entropy is query-time (current state), dH is the recorded
# assignment trajectory — the issue's stale-fold repro, indexed stores,
# observe/trajectory refresh, query purity (asking never perturbs dH),
# and scalar-path sanity.
echo "[128] Observer Query-Time Entropy"
check_eigs_suite "all query-time entropy checks" test_entropy_query_time.eigs "All tests passed"
echo ""

# [129] Warm-thunk invocation under MT (#728). A chunk JIT-compiled on main
# BEFORE the first spawn was runnable from workers (#296 gates compiling
# only); every invocation wrote the shared chunk->jit_advance and the
# in-thunk name helpers filled the shared inline caches — write/write races
# across workers. Invocation is now gated on !g_vm_multithreaded (matching
# the OSR site); workers interpret. Values pinned here; race-freedom is
# gated by test_tsan.sh (same program in its slice).
echo "[129] Warm-Thunk MT Invocation Gate (#728)"
check_eigs_suite "warm thunk not entered by workers, exact results (float)" test_spawn_jit_warm.eigs "All tests passed" helper
jit_fixture_path test_spawn_jit_warm_int || exit 1
check_eigs_suite "warm thunk not entered by workers, exact results (int)" "$JIT_FIXTURE_PATH" "All tests passed" helper
echo ""

# [130] JIT decref runs the #307 cycle-root hook (#728). A cycle whose
# registration was cleared by a mid-run collection and whose last external
# ref then drops in EMITTED code (OSR loop body) was invisible to the exit
# collector — 136 bytes leaked. STRICT exit gate like [106]: a LeakSanitizer
# exit here is the regression, not a tolerated leak.
echo "[130] JIT Decref Cycle-Root Hook (#728)"
TOTAL=$((TOTAL + 1))
JCR_OUTPUT=$(./eigenscript ../tests/test_jit_cycle_root.eigs </dev/null 2>&1); JCR_RC=$?
if [ "$JCR_RC" = "0" ] && echo "$JCR_OUTPUT" | grep -q "All tests passed"; then
    PASS=$((PASS + 1))
    echo "  PASS: natively-dropped cycle re-registered and collected (leak-clean)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: JIT cycle-root hook (rc=$JCR_RC — must be leak-clean)"
    echo "$JCR_OUTPUT" | grep -iE "FAIL|LeakSanitizer|assert|error" | head -5
fi
echo ""

# [131] --api surface index (#734). One call answers "does X exist, and is
# it builtin / extension / lib". Builtins come from the live registry
# (never a hand list, #459), extensions from ext_names.h by group, lib
# functions from lib/*.eigs with their parameter lists. Pins the three
# kinds, the params capture, the sort_by-is-a-builtin / filter-is-lib
# split that misled agents, and that --json is valid JSON when python3
# is present.
echo "[131] --api Surface Index (#734)"
API_OUT=$(./eigenscript --api 2>&1); API_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$API_RC" = "0" ] \
   && grep -q "^builtin sort_by$" <<< "$API_OUT" \
   && grep -q "^extension net net_dial$" <<< "$API_OUT" \
   && grep -q "^lib list.filter(items, fn)$" <<< "$API_OUT" \
   && ! grep -q "^builtin filter$" <<< "$API_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: builtin/extension/lib kinds + params + the filter/sort_by split"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: --api text surface (rc=$API_RC)"
    head -3 <<< "$API_OUT"
fi
TOTAL=$((TOTAL + 1))
if command -v python3 >/dev/null 2>&1; then
    # The binary's exit is read before python sees its text (#2322).
    API_JSON=$(./eigenscript --api --json 2>/dev/null); API_JSON_RC=$?
    API_JSON_OK=$(printf '%s' "$API_JSON" | python3 -c "
import json, sys
d = json.load(sys.stdin)
ok = ('sort_by' in d['builtins']
      and 'filter' not in d['builtins']
      and 'net_dial' in d['extensions']['net']
      and any(e['module'] == 'list' and e['name'] == 'filter'
              and e['params'] == ['items', 'fn'] for e in d['lib']))
print('OK' if ok else 'BAD')
" 2>&1)
    if [ "$API_JSON_RC" -eq 0 ] && [ "$API_JSON_OK" = "OK" ]; then
        PASS=$((PASS + 1))
        echo "  PASS: --api --json parses and carries the same facts"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: --api --json (rc=$API_JSON_RC: $API_JSON_OK)"
    fi
else
    PASS=$((PASS + 1))
    echo "  SKIP (counted as pass): python3 not available for JSON validation"
fi
echo ""

# [89] Executable documentation — EVERY eigenscript fence in the twelve
# documents below is EXECUTED (opt-OUT since 2026-09-16): a fence paired with
# an ```output block is compared byte-for-byte, a fence tagged
# `eigenscript fragment k=v ...` is run with its free names bound and must
# finish clean, a fence tagged `eigenscript nocheck <reason>` states why it is
# not run, and an untagged unpaired fence FAILS. Per-file populations are
# pinned in tests/test_doc_examples.py. Skips without python3.
#
# The file list is the gate's POPULATION: a document dropped from this line
# stops being checked, so the checker itself fails when the run does not cover
# every pinned row ("Doc populations pinned: N of M"), and DOC_POPULATIONS
# below pins the count here too — the two must agree. #1991 keeps both
# observer guides in this set because both carry executable fences.
DOC_FILES_ARG="$TESTS_DIR/../README.md $TESTS_DIR/../docs/llms.txt \
$TESTS_DIR/../docs/SPEC.md $TESTS_DIR/../docs/COMPARISON.md \
$TESTS_DIR/../docs/CONCURRENCY.md $TESTS_DIR/../docs/STDLIB.md \
$TESTS_DIR/../docs/SYNTAX.md $TESTS_DIR/../docs/PREDICATES.md \
$TESTS_DIR/../docs/DIAGNOSTICS.md $TESTS_DIR/../docs/OBSERVER.md \
$TESTS_DIR/../docs/BUILTINS.md $TESTS_DIR/../docs/LANGUAGE_CONTRACT.md \
$TESTS_DIR/../docs/UI.md"
DOC_POPULATIONS=13
# ROUND 13 — A WINDOW THAT CANNOT HIDE THE CAUSE.
# Round 8 made these sections print the child's own words instead of grepping
# for "^RED", and that was right. The BOUND it chose (20 lines) then spent
# three rounds hiding the one part anybody needed: the docs-claims PATHS class
# prints its classifiers and its per-file work near the TOP of a ~110-line
# report, and the failure that has kept macOS red is visible only there. A tail
# is the wrong shape for a report whose beginning is its evidence.
#
# So: print EVERYTHING, up to 500 lines. Why a bound at all, and why that one
# is safe. The gate's green report is 110 lines and a fully failing one is a
# few hundred (one RED per unresolved claim, and a run that red on every claim
# would be reporting a broken TREE, not a broken gate). 500 covers that with
# room. And when the bound does bite, it is not a tail: the first 250 lines
# (banner, classifiers, the class that died) AND the last 250 (the per-class
# summary the gate now prints LAST) both survive, with the elision counted in
# between. There is no shape of output in which this drops both ends.
print_captured() { # label  text
    local __pc_label="$1" __pc_text="$2" __pc_n
    __pc_n=$(printf '%s\n' "$__pc_text" | grep -c . || true)
    echo "  ---- $__pc_label ($__pc_n line(s)) ----"
    if [ "${__pc_n:-0}" -le 500 ]; then
        printf '%s\n' "$__pc_text" | sed 's/^/    | /'
    else
        printf '%s\n' "$__pc_text" | head -250 | sed 's/^/    | /'
        echo "    | ......... $((__pc_n - 500)) line(s) elided; the per-class SUMMARY is printed LAST and survives below ........."
        printf '%s\n' "$__pc_text" | tail -250 | sed 's/^/    | /'
    fi
}

echo "[89] Doc Examples (README + llms.txt + docs/*.md, every fence executed)"
if command -v python3 >/dev/null 2>&1; then
    # shellcheck disable=SC2086
    DOC_OUTPUT=$(python3 "$TESTS_DIR/test_doc_examples.py" $DOC_FILES_ARG 2>&1)
    DOC_RC=$?
    child_counts DOC "$DOC_OUTPUT"
    TOTAL=$((TOTAL + DOC_PASS + DOC_FAIL))
    PASS=$((PASS + DOC_PASS))
    FAIL=$((FAIL + DOC_FAIL))
    if [ "$DOC_FAIL" -gt 0 ]; then
        echo "  FAIL: $DOC_FAIL doc example(s) diverge from the implementation (rc=$DOC_RC)"
        echo "$DOC_OUTPUT" | grep -A8 "FAIL:" | head -20
        # ROUND 8: the grep above finds a FAILING EXAMPLE. If the checker died
        # for some other reason — a Python traceback, an import error, a
        # platform difference — that grep finds nothing and the operator is
        # left guessing, which is exactly what cost the macOS job two rounds.
        # So the tail goes out too, always, prefixed as the tool's own words.
        print_captured "doc-example checker, VERBATIM" "$DOC_OUTPUT"
    elif [ "$DOC_RC" -ne 0 ]; then
        TOTAL=$((TOTAL + 1))
        FAIL=$((FAIL + 1))
        echo "  FAIL: doc-example gate exited $DOC_RC without a failing example; its output follows verbatim"
        print_captured "doc-example checker, VERBATIM" "$DOC_OUTPUT"
    else
        echo "  PASS: all $DOC_PASS doc examples ran and match"
    fi

    # §121: "some examples ran" is what a gutted gate also prints. The checker
    # reports how many PINNED documents this run actually covered; the suite
    # requires the exact number, so dropping a file from DOC_FILES_ARG is red
    # here instead of silently shrinking the population.
    TOTAL=$((TOTAL + 1))
    if printf '%s\n' "$DOC_OUTPUT" | grep -qF "Doc populations pinned: $DOC_POPULATIONS of $DOC_POPULATIONS row(s) applied"; then
        PASS=$((PASS + 1))
        echo "  PASS: all $DOC_POPULATIONS pinned doc populations were examined"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: the doc gate did not report $DOC_POPULATIONS of $DOC_POPULATIONS pinned populations"
        printf '%s\n' "$DOC_OUTPUT" | grep -E "populations pinned|population " | head -14
    fi

else
    section_skip "python3 not available"
fi
echo ""

# [90] Error examples — examples/errors/*.eigs must exit nonzero and
# print their declared '# expect-error:' message.
echo "[90] Error Examples"
ERR_OUTPUT=$(CHILD_TALLY="Error examples" bash "$TESTS_DIR/test_error_examples.sh" 2>&1)
child_counts ERR "$ERR_OUTPUT"
TOTAL=$((TOTAL + ERR_PASS + ERR_FAIL))
PASS=$((PASS + ERR_PASS))
FAIL=$((FAIL + ERR_FAIL))
if [ "$ERR_FAIL" -gt 0 ]; then
    echo "  FAIL: $ERR_FAIL error example(s)"
    echo "$ERR_OUTPUT" | grep -A3 "FAIL:" | head -12
else
    echo "  PASS: all $ERR_PASS error examples fail as documented"
fi
echo ""

echo "[91] Module Cache"
# Phase 0a of the package design: repeat imports of the same resolved
# path share one dict + Env (no body re-execution). modcache_fixture.eigs
# prints FIXTURE_RAN at top level exactly once; test_module_cache.eigs
# imports it twice and verifies bindings + cached fns still work.
MC_OUTPUT=$(./eigenscript "../tests/test_module_cache.eigs" </dev/null 2>&1); MC_RC=$?
MC_RUNS=$(echo "$MC_OUTPUT" | grep -c "^FIXTURE_RAN$" || true)
if rc_ok "$MC_RC" "$MC_OUTPUT" \
   && [ "$MC_RUNS" = "1" ] \
   && echo "$MC_OUTPUT" | grep -q "PASS: greeting bound" \
   && echo "$MC_OUTPUT" | grep -q "PASS: fn from cached module works"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: module cache: body runs once + bindings + fns"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: module cache (rc=$MC_RC, fixture_runs=$MC_RUNS)"
    echo "$MC_OUTPUT" | head -10
fi
echo ""

echo "[115] Circular Import/Load Guard (#496)"
# A mutual import (a→b→a) or load_file (a↔b) used to recurse through
# vm_execute until the C stack overflowed — SIGSEGV, rc=139, uncatchable.
# The in-flight load stack now detects the cycle and raises a catchable
# EK_IO error. Generated in a temp dir (multi-file, not worth committing).
# Checks: (1) mutual import raises, no segfault; (2) it's try/catch-able;
# (3) mutual load_file raises, no segfault.
CIRC_DIR=$(mktemp -d /tmp/eigs_circ_XXXX)
printf 'import b\n'                 > "$CIRC_DIR/a.eigs"
printf 'import a\n'                 > "$CIRC_DIR/b.eigs"
printf 'import a\nprint of "ok"\n'  > "$CIRC_DIR/main.eigs"
printf 'try:\n    import a\ncatch e:\n    print of e.kind\n    print of "CAUGHT"\n' > "$CIRC_DIR/catch.eigs"
printf 'load_file of "lb.eigs"\n'   > "$CIRC_DIR/la.eigs"
printf 'load_file of "la.eigs"\n'   > "$CIRC_DIR/lb.eigs"
BIN_ABS="$PWD/eigenscript"
CI_IMP=$( cd "$CIRC_DIR" && "$BIN_ABS" main.eigs </dev/null 2>&1 ); CI_IMP_RC=$?
CI_CAT=$( cd "$CIRC_DIR" && "$BIN_ABS" catch.eigs </dev/null 2>&1 ); CI_CAT_RC=$?
# Capture rc directly off the substitution (a trailing `| grep` would make
# $? grep's exit, not eigenscript's); strip the [load_file] debug lines after.
CI_LF=$( cd "$CIRC_DIR" && "$BIN_ABS" la.eigs </dev/null 2>&1 ); CI_LF_RC=$?
# Classify the raw capture before the debug lines are stripped (#2306).
rc_expect 1 "$CI_LF_RC" "$CI_LF"; CI_LF_OK=$?
CI_LF=$(echo "$CI_LF" | grep -v '^\[load_file\]')
rm -rf "$CIRC_DIR"
TOTAL=$((TOTAL + 1))
CI_OK=1
# rc=1 (raised, uncaught) and NOT 139 (segfault); message present.
# Exit codes are exact and the output must carry no sanitizer report (#2306).
if rc_expect 1 "$CI_IMP_RC" "$CI_IMP" && echo "$CI_IMP" | grep -q "circular dependency"; then
    echo "  PASS: mutual import raises (no SIGSEGV)"
else
    echo "  FAIL: mutual import (rc=$CI_IMP_RC out='$CI_IMP')"; CI_OK=0
fi
if rc_expect 0 "$CI_CAT_RC" "$CI_CAT" && echo "$CI_CAT" | grep -q "^CAUGHT$"; then
    echo "  PASS: circular import is try/catch-able"
else
    echo "  FAIL: circular import not catchable (rc=$CI_CAT_RC out='$CI_CAT')"; CI_OK=0
fi
if [ "$CI_LF_OK" -eq 0 ] && echo "$CI_LF" | grep -q "circular dependency"; then
    echo "  PASS: mutual load_file raises (no SIGSEGV)"
else
    echo "  FAIL: mutual load_file (rc=$CI_LF_RC out='$CI_LF')"; CI_OK=0
fi
[ "$CI_OK" -eq 1 ] && PASS=$((PASS + 1)) || FAIL=$((FAIL + 1))
echo ""

echo "[115b] load_file quiet by default (#560)"
# A successful load_file used to print an unconditional "[load_file]
# Loading ..." banner to stderr per call — 17 lines of runtime chatter
# before a consumer CLI's own output. Default is silent now (no other
# successful builtin announces itself); EIGS_VERBOSE_LOAD=1 re-enables
# the development banner.
QL_DIR=$(mktemp -d /tmp/eigs_quietload_XXXX)
printf 'print of "frag"\n'              > "$QL_DIR/frag.eigs"
printf 'load_file of "frag.eigs"\n'     > "$QL_DIR/main.eigs"
QL_ERR=$( cd "$QL_DIR" && "$BIN_ABS" main.eigs </dev/null 2>&1 >/dev/null )
QL_ERR_RC=$?
check_program_status "Quiet load_file run completed" "$QL_ERR_RC" "$QL_ERR"
QL_VERB=$( cd "$QL_DIR" && EIGS_VERBOSE_LOAD=1 "$BIN_ABS" main.eigs </dev/null 2>&1 >/dev/null )
QL_VERB_RC=$?
check_program_status "Verbose load_file run completed" "$QL_VERB_RC" "$QL_VERB"
rm -rf "$QL_DIR"
TOTAL=$((TOTAL + 1))
QL_OK=1
if [ -z "$QL_ERR" ]; then
    echo "  PASS: successful load_file emits nothing on stderr"
else
    echo "  FAIL: load_file stderr not empty: '$QL_ERR'"; QL_OK=0
fi
if echo "$QL_VERB" | grep -q '^\[load_file\] Loading'; then
    echo "  PASS: EIGS_VERBOSE_LOAD=1 re-enables the banner"
else
    echo "  FAIL: EIGS_VERBOSE_LOAD banner missing: '$QL_VERB'"; QL_OK=0
fi
[ "$QL_OK" -eq 1 ] && PASS=$((PASS + 1)) || FAIL=$((FAIL + 1))
echo ""

echo "[92] Module Resolve Base"
# Phase 0b: an `import` inside a module resolves relative to *that
# module's* directory, not the main script's. Shell-driven because
# `import` only takes bare identifiers — we need a HOME-override +
# symlink dance to put a "wrapper" module in a subdir whose peer.eigs
# is reachable only if resolution anchors at the wrapper's own dir.
TOTAL=$((TOTAL + 1))
if EIGENSCRIPT="./eigenscript" bash "$TESTS_DIR/test_module_resolve_base.sh" >/dev/null 2>&1; then
    echo "  PASS: nested import anchors at module dir"
    PASS=$((PASS + 1))
else
    echo "  FAIL: module resolve base"
    EIGENSCRIPT="./eigenscript" bash "$TESTS_DIR/test_module_resolve_base.sh" 2>&1 | head -10
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[93] eigs_modules Resolver"
# Phase 0c: `import name` looks up eigs_modules/<name>/<name>.eigs by
# walking upward from the importing file's directory until it hits the
# project root (a directory containing eigs.json). Both the find and
# the project-root halt are exercised.
TOTAL=$((TOTAL + 1))
EM_OUT=$(EIGENSCRIPT="./eigenscript" bash "$TESTS_DIR/test_eigs_modules_resolve.sh" 2>&1); EM_RC=$?
if [ "$EM_RC" = "0" ] \
   && echo "$EM_OUT" | grep -q "PASS: eigs_modules walk-up finds project-root package" \
   && echo "$EM_OUT" | grep -q "PASS: eigs.json halts the walk"; then
    echo "  PASS: walk-up resolves project-root package"
    echo "  PASS: eigs.json halts the walk"
    PASS=$((PASS + 1))
else
    echo "  FAIL: eigs_modules resolver"
    echo "$EM_OUT" | head -10
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[93b] Tensor builtins on buffers (#1093)"
# #1093: every tensor builtin that accepts a flat numeric list accepts a
# VAL_BUFFER in the same position, and returns a buffer where the input was a
# buffer. Each check is a list/buffer PAIR whose numeric output must be
# byte-identical, so reverting any one converted guard turns that pair red.
# Also pins Part 2: `zeros of n` is a buffer, `zeros of [r, c]` stays a list.
check_eigs_suite "tensor builtins accept buffers; zeros of n is a buffer" \
    "test_tensor_buffer_inputs.eigs" "TENSOR_BUFFER_INPUTS_ALL_PASS"
echo ""

echo "[94] --pkg dispatcher"
# Phase 1a of the package design: --pkg dispatcher, manifest read/write,
# help, list, add (manifest-only — git fetch is Phase 1b), unknown
# subcommand exits nonzero, plus the bare-name rejection that the
# namespaced-identifier rule added.
TOTAL=$((TOTAL + 1))
PKG_OUT=$(EIGENSCRIPT="./eigenscript" bash "$TESTS_DIR/test_pkg_skeleton.sh" 2>&1); PKG_RC=$?
PKG_PASS=$(echo "$PKG_OUT" | grep -c "^  PASS:" || true)
if [ "$PKG_RC" = "0" ] && [ "$PKG_PASS" = "7" ]; then
    echo "$PKG_OUT" | grep "^  PASS:"
    PASS=$((PASS + 1))
else
    echo "  FAIL: --pkg skeleton (rc=$PKG_RC, passes=$PKG_PASS)"
    echo "$PKG_OUT" | head -15
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[95] --pkg fetch"
# Phase 1b: --pkg add and --pkg install actually shell out to git
# against a local file:// repo. Verifies the clone lands in
# eigs_modules/, the lockfile records the resolved commit, the
# clone is importable through Phase 0c's eigs_modules resolver, and
# the lockfile wins over a force-pushed tag. Also asserts bare names
# are rejected (namespaced-identifier rule).
TOTAL=$((TOTAL + 1))
PKG2_OUT=$(EIGENSCRIPT="./eigenscript" bash "$TESTS_DIR/test_pkg_fetch.sh" 2>&1); PKG2_RC=$?
child_counts PKG2 "$PKG2_OUT"
PKG2_SKIP=$(echo "$PKG2_OUT" | grep -c "^  SKIP:" || true)
if [ "$PKG2_RC" = "0" ] && [ "$PKG2_FAIL" = "0" ] && [ "$PKG2_PASS" = "11" ]; then
    echo "$PKG2_OUT" | grep "^  PASS:"
    PASS=$((PASS + 1))
elif [ "$PKG2_RC" = "0" ] && [ "$((PKG2_PASS + PKG2_FAIL))" -eq 0 ] && [ "$PKG2_SKIP" -gt 0 ]; then
    # A skipped child asserted nothing, so refund this section's one slot.
    TOTAL=$((TOTAL - 1))
    PKG2_SKIP_LINE=$(echo "$PKG2_OUT" | grep "^  SKIP:" | head -1)
    section_skip "$PKG2_SKIP_LINE"
else
    echo "  FAIL: --pkg fetch (rc=$PKG2_RC, passes=$PKG2_PASS)"
    echo "$PKG2_OUT" | head -20
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[96] --pkg verify + update"
# Phase 1c: --pkg verify (re-hash trees against lockfile) and --pkg
# update (re-resolve manifest tag to a new commit and re-lock).
# Drives both against a local file:// source repo.
TOTAL=$((TOTAL + 1))
PKG3_OUT=$(EIGENSCRIPT="./eigenscript" bash "$TESTS_DIR/test_pkg_verify_update.sh" 2>&1); PKG3_RC=$?
child_counts PKG3 "$PKG3_OUT"
PKG3_SKIP=$(echo "$PKG3_OUT" | grep -c "^  SKIP:" || true)
if [ "$PKG3_RC" = "0" ] && [ "$PKG3_FAIL" = "0" ] && [ "$PKG3_PASS" = "7" ]; then
    echo "$PKG3_OUT" | grep "^  PASS:"
    PASS=$((PASS + 1))
elif [ "$PKG3_RC" = "0" ] && [ "$((PKG3_PASS + PKG3_FAIL))" -eq 0 ] && [ "$PKG3_SKIP" -gt 0 ]; then
    # A skipped child asserted nothing, so refund this section's one slot.
    TOTAL=$((TOTAL - 1))
    PKG3_SKIP_LINE=$(echo "$PKG3_OUT" | grep "^  SKIP:" | head -1)
    section_skip "$PKG3_SKIP_LINE"
else
    echo "  FAIL: --pkg verify+update (rc=$PKG3_RC, passes=$PKG3_PASS)"
    echo "$PKG3_OUT" | head -30
    FAIL=$((FAIL + 1))
fi
echo ""

echo "[96b] --pkg argv injection"
# Security regression: eigs.json / eigs.lock.json values reach git argv, and a
# leading '-' is parsed as an option even after positionals — a lockfile
# "commit": "--upload-pack=<cmd>; git-upload-pack" made `--pkg install` execute
# <cmd>, contradicting pkg.eigs's "no code runs during install" guarantee.
# Third check guards against over-blocking a legitimate install.
TOTAL=$((TOTAL + 1))
PKG4_OUT=$(EIGENSCRIPT="./eigenscript" bash "$TESTS_DIR/test_pkg_argv_injection.sh" 2>&1); PKG4_RC=$?
child_counts PKG4 "$PKG4_OUT"
PKG4_SKIP=$(echo "$PKG4_OUT" | grep -c "^  SKIP:" || true)
if [ "$PKG4_RC" = "0" ] && [ "$PKG4_FAIL" = "0" ] && [ "$PKG4_PASS" = "3" ]; then
    echo "$PKG4_OUT" | grep "^  PASS:"
    PASS=$((PASS + 1))
elif [ "$PKG4_RC" = "0" ] && [ "$((PKG4_PASS + PKG4_FAIL))" -eq 0 ] && [ "$PKG4_SKIP" -gt 0 ]; then
    # A skipped child asserted nothing, so refund this section's one slot.
    TOTAL=$((TOTAL - 1))
    PKG4_SKIP_LINE=$(echo "$PKG4_OUT" | grep "^  SKIP:" | head -1)
    section_skip "$PKG4_SKIP_LINE"
else
    echo "  FAIL: --pkg argv injection (rc=$PKG4_RC, passes=$PKG4_PASS)"
    echo "$PKG4_OUT" | head -20
    FAIL=$((FAIL + 1))
fi
echo ""

# ---- stdlib lint gate: every lib/*.eigs must parse clean AND be free of
# ---- error-severity findings ----
# Regression guard for the keyword-shadow class: an identifier shadowing a
# reserved keyword (lab.eigs's `stable`, functional.eigs's `when`) is a parse
# error that load_file used to silently swallow, so a broken stdlib helper was
# invisible. --lint parses without executing and prints "Parse error line" on a
# genuine parse error (its nonzero exit also covers style warnings, so grep the
# message rather than the exit code).
#
# #874: the grep was the WHOLE gate, so it also filtered out E-class findings,
# which are not style — two real `E003 undefined name` errors sat in
# lib/ui_layout.eigs at v0.38.0 while this section stayed green, and the
# section's own comment ("a broken stdlib helper was invisible") reads as
# broader coverage than a parse check has. Severity now comes from
# `--lint --json`, so an E-class finding fails the gate the same way a parse
# error does. W-class stays advisory (the stdlib carries known W002/W012/W021
# noise; promoting those is a separate cleanup).
echo "[stdlib] lint-gate every lib/*.eigs (--lint: parse errors + E-class findings)"
for libf in ../lib/*.eigs; do
    TOTAL=$((TOTAL + 1))
    # --lint-level error: exit 1 means a parse error or an E-class finding and
    # nothing else (W-class stays advisory), so the exit is read too (#2322).
    PC_RUN=$(./eigenscript --lint --lint-level error "$libf" 2>&1); PC_RC=$?
    PC_OUT=$(grep -iE 'Parse error line' <<< "$PC_RUN")
    # One JSON array per file; an E-class object is `"severity":"error"`.
    E_RUN=$(./eigenscript --lint --lint-level error --json "$libf" 2>/dev/null); E_RC=$?
    E_OUT=$(grep -oE '\{[^{}]*"severity":"error"[^{}]*\}' <<< "$E_RUN")
    if [ -z "$PC_OUT" ] && [ -z "$E_OUT" ] && rc_ok "$PC_RC" "$PC_RUN" && rc_ok "$E_RC" "$E_RUN"; then
        PASS=$((PASS + 1))
    elif [ -z "$PC_OUT" ] && [ -z "$E_OUT" ]; then
        echo "  FAIL: $(basename "$libf"): --lint exited $PC_RC, --lint --json exited $E_RC, with no error finding"
        printf '%s\n' "$PC_RUN" | tail -3
        FAIL=$((FAIL + 1))
    elif [ -n "$PC_OUT" ]; then
        echo "  FAIL: $(basename "$libf") has a parse error:"
        printf '%s\n' "$PC_OUT" | head -3
        FAIL=$((FAIL + 1))
    else
        echo "  FAIL: $(basename "$libf") has error-severity lint findings:"
        printf '%s\n' "$E_OUT" | head -3
        echo "    (a fragment of a larger composer declares it with"
        echo "     '# lint: loaded-by <relpath>' — see docs/DIAGNOSTICS.md)"
        FAIL=$((FAIL + 1))
    fi
done
echo ""

# [97] Example programs — every examples/*.eigs (and examples/stem/*.eigs)
# must run to a clean exit. examples/errors/ is covered by [90].
#
# #886: the gfx demos used to be skipped by CONTENT (`grep gfx_`), which is
# unconditional — so NO build variant ever ran them, and one sat broken
# (`ui._layout`, a private member) until an unrelated PR deleted the line by
# accident. They are now skipped only when the binary lacks gfx, and run under
# the dummy video driver otherwise. The net demos still need `make net` and a
# free port, so they stay content-skipped.
#
# A gfx demo emits EIGS_GFX_READY immediately before entering its interactive
# event loop when the harness opts in with the same-named environment variable.
# Under the dummy driver no quit event ever arrives, so a timeout is expected,
# but it is a pass only when the readiness marker proves setup reached the loop.
# This section deliberately does NOT verify loop behavior; [132] and the lib/ui
# sections own that.
#
# Every gfx run is memory-capped: an unbounded UI run can take the whole box.
# Each runs from its own directory (so relative paths resolve) with stdin
# closed.
EX_GFX_PROBE=$(mktemp /tmp/eigs_ex_gfx_XXXXXX.eigs)
echo 'print of (gfx_text_width of ["m", 1])' > "$EX_GFX_PROBE"
EX_HAS_GFX=0
if ! ./eigenscript "$EX_GFX_PROBE" 2>&1 | grep -q "undefined variable"; then EX_HAS_GFX=1; fi
rm -f "$EX_GFX_PROBE"
echo "[97] Example programs (examples/*.eigs)"
EX_PASS=0; EX_FAIL=0; EX_SKIP=0
EIGS_ABS="$(pwd)/eigenscript"
# Runaway guard reuses the shared $EIGS_TMO (defined near the top). The old
# `timeout 60` here was a latency assertion in disguise: invariant_weak.eigs
# takes ~60.5s standalone under ASan and tripped the 60s guard under suite load
# (#616). $EIGS_TMO's generous budget keeps this a runaway backstop, not a perf
# gate — a genuine hang still fails, a slow-but-working example does not.
for f in $(find ../examples -name '*.eigs' -not -path '*/errors/*' | sort); do
    if grep -q 'net_listen' "$f"; then EX_SKIP=$((EX_SKIP + 1)); continue; fi
    if grep -q 'gfx_' "$f"; then
        if [ "$EX_HAS_GFX" != "1" ]; then EX_SKIP=$((EX_SKIP + 1)); continue; fi
        # #886: require the explicit pre-loop marker: rc 124 alone could also
        # mean setup hung. Memory-capped — an unbounded
        # UI run can take the whole machine.
        EX_OUT=$( cd "$(dirname "$f")" && EIGS_GFX_READY=1 \
                  gfx_headless_run 3 "$EIGS_ABS" "$(basename "$f")" </dev/null 2>&1 ); EX_RC=$?
        if { [ "$EX_RC" = "124" ] || [ "$EX_RC" = "0" ]; } && \
           printf '%s\n' "$EX_OUT" | grep -qx "EIGS_GFX_READY"; then
            EX_PASS=$((EX_PASS + 1))
        else
            echo "  FAIL($EX_RC): $f (gfx demo did not reach its event loop)"
            printf '%s\n' "$EX_OUT" | tail -2 | sed 's/^/      /'
            EX_FAIL=$((EX_FAIL + 1))
        fi
        continue
    fi
    EX_OUT=$( cd "$(dirname "$f")" && $EIGS_TMO "$EIGS_ABS" "$(basename "$f")" </dev/null 2>&1 ); EX_RC=$?
    if [ "$EX_RC" = "124" ]; then
        echo "  FAIL(124): $f (timed out after ${EIGS_TEST_TIMEOUT}s — runaway)"
        EX_FAIL=$((EX_FAIL + 1))
    elif rc_ok "$EX_RC" "$EX_OUT"; then
        EX_PASS=$((EX_PASS + 1))
    else
        echo "  FAIL($EX_RC): $f"
        printf '%s\n' "$EX_OUT" | tail -1 | sed 's/^/      /'
        EX_FAIL=$((EX_FAIL + 1))
    fi
done
TOTAL=$((TOTAL + EX_PASS + EX_FAIL))
PASS=$((PASS + EX_PASS))
FAIL=$((FAIL + EX_FAIL))
if [ "$EX_FAIL" -gt 0 ]; then
    echo "  FAIL: $EX_FAIL example(s) errored"
else
    if [ "$EX_HAS_GFX" = "1" ]; then
        echo "  PASS: all $EX_PASS example programs run clean (gfx demos included; $EX_SKIP net skipped)"
    else
        echo "  PASS: all $EX_PASS example programs run clean ($EX_SKIP gfx/net skipped — no gfx build)"
    fi
fi
echo ""

# [99za] Front-door reference checks: paths, CLI flags, Makefile targets,
# stdlib/builtin calls and executable-fence enrolment. See docs/CI.md.
echo "[99za] Doc references"
TOTAL=$((TOTAL + 1))
CLAIMS_OUTPUT=$(bash "$TESTS_DIR/../tools/docs_claims_check.sh" 2>&1)
CLAIMS_RC=$?
if [ "$CLAIMS_RC" -eq 0 ]; then
    PASS=$((PASS + 1))
    printf '%s\n' "$CLAIMS_OUTPUT" | grep -E "^docs-claims: OK"
else
    FAIL=$((FAIL + 1))
    # ROUND 8: print the tool's OWN WORDS, not a grep for "^RED". The macOS job
    # sat at rc=2 for two rounds with 28 of 30 plants "ABSENT" and the reason
    # never reached the log, because a parse error or an early die matches
    # neither "^RED" nor "^      ". The #988 discipline — a child that exited
    # without completing is not trustworthy and must print what it had —
    # applies to a gate as much as to a test.
    echo "  FAIL: doc-claims gate exited $CLAIMS_RC; its ENTIRE output follows verbatim (the class summary is at the end)"
    print_captured "doc-claims gate, VERBATIM" "$CLAIMS_OUTPUT"
fi

echo ""

# [99zb0] Precheck reads the same strict receipt that the suite reads (#1355).
echo "[99zb0] Precheck row-classification self-test"
TOTAL=$((TOTAL + 1))
PRECHECK_CLASS_OUTPUT=$(bash "$TESTS_DIR/../tools/precheck.sh" --selftest 2>&1)
PRECHECK_CLASS_RC=$?
PRECHECK_CLASS_PASS=$(printf '%s\n' "$PRECHECK_CLASS_OUTPUT" | grep -c '^PASS:' || true)
PRECHECK_CLASS_SUMMARY=$(printf '%s\n' "$PRECHECK_CLASS_OUTPUT" | sed -n 's/^precheck-selftest: \([0-9][0-9]*\)\/\([0-9][0-9]*\) passed, 0 failed$/\1 \2/p')
PRECHECK_CLASS_FAILS=$(printf '%s\n' "$PRECHECK_CLASS_OUTPUT" | grep -c '^FAIL' || true)
if [ "$PRECHECK_CLASS_RC" -eq 0 ] && [ "$PRECHECK_CLASS_PASS" -gt 0 ] && [ "$PRECHECK_CLASS_FAILS" -eq 0 ] \
   && [ "$PRECHECK_CLASS_SUMMARY" = "$PRECHECK_CLASS_PASS $PRECHECK_CLASS_PASS" ]; then
    PASS=$((PASS + 1)); echo "  PASS: run-gate pass/fail/skip/no-verdict/identity/platform/no-binary cases"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: precheck row classifier self-test (rc=$PRECHECK_CLASS_RC)"
    print_captured "precheck classifier, VERBATIM" "$PRECHECK_CLASS_OUTPUT"
fi
echo ""

# [99zb] Portability audit — every tracked *.sh PARSED by the OLDEST bash on
# the machine, AND this repo's shell gates RUN under it.
#
# ROUND 14: parsing was never enough. The oracle was built in round 10 and used
# only as `bash32 -n`; rounds 11, 12 and 13 each shipped a fix for a macOS
# failure `-n` called clean, and each was diagnosed on CI days later. The cause
# was a RUNTIME error — bash 3.2 scans `<( … )` for its closing paren without
# honouring comments, so an apostrophe in a comment inside one opens a quote
# that never closes, at execution. A parser cannot see that; running can, and
# the whole docs-claims gate runs under 3.2 in ~20 s. When no old bash is
# present the check ANNOUNCES the skip and prints both counts, so it can never
# read as a completed audit. See docs/CI.md.
echo "[99zb] Portability audit (oldest bash: parse every script, RUN the gates)"
TOTAL=$((TOTAL + 1))
PORT_OUTPUT=$(bash "$TESTS_DIR/../tools/portability_parse_check.sh" 2>&1)
PORT_RC=$?
printf '%s\n' "$PORT_OUTPUT" | grep -E "^portability(-parse|-run)?: (oracle|OK|ok|SKIPPED|NO OLD BASH|and |looked for|rejected by|every candidate|this machine|this run proves|tools/portability)" | head -14
. "$TESTS_DIR/../tools/portability_verdict.sh"
portability_verdict "$PORT_RC" "$PORT_OUTPUT"
# Receipt classification is shared with contributor precheck so the local and
# suite gates cannot disagree about identity, skips, or missing verdicts (#1355).
# rc 0 is not enough: a verdict line must be PRESENT. A tool that died after
# printing nothing also exits 0 if its last command did (mechanical-gates §121,
# applied to the section rather than the tool).
if [ "$PORT_VERDICT" = FAIL ]; then
    FAIL=$((FAIL + 1))
    echo "  FAIL: $PORT_VERDICT_REASON"
    print_captured "portability audit, VERBATIM" "$PORT_OUTPUT"
elif [ "$PORT_VERDICT" = SKIP ]; then
    # #1326: no old bash here, so nothing was parsed or run under one. That
    # used to count as a PASS, indistinguishable from a lane that ran the
    # audit; it is a section-level skip and is tallied as one.
    TOTAL=$((TOTAL - 1))
    section_skip "no bash <= $PORT_OLD_MAJOR_MAX on this machine — portability audit not run (install one at ~/.local/bin/bash32)"
elif [ "$PORT_RC" -eq 0 ]; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: a tracked shell script does not PARSE, or a gate does not RUN, under the oldest bash here (rc=$PORT_RC)"
    print_captured "portability audit, VERBATIM" "$PORT_OUTPUT"
fi

echo ""

# [99zc] String index/scan must scale LINEARLY (#1183).
#
# `VAL_STR` carried a bare `char *` and no length while every sibling type in
# the same union cached one, so every `s[i]` called strlen(3) on the whole
# string: indexing was O(n) and a character scan O(n^2). Measured before the
# fix, 39% of the self-hosting compiler's runtime (ouroboros -- a LEXER) was
# __strlen_sse2, and its self-compile dropped 37% when the length moved into
# the Value (PR #1185). This gate is what stops that coming back.
#
# It asserts the SHAPE of the growth -- a doubling RATIO, linear ~2.0 against
# quadratic ~4.0 -- and never a wall-clock budget, so it is a claim about the
# algorithm and not about the machine (mechanical-gates §120).
#
# RUNTIME IDENTITY AT THE ENROLMENT BOUNDARY (#1188). The child accepts an
# `EIGS=` override, which is what lets a person drive it against an old build
# -- and the first cut of this section did not BIND it, reasoning instead that
# the child's default resolves to $EIGS_BIN from this suite's cwd. True, and
# useless: it is only the default. A blind critic exported EIGS at a healthy
# binary, ran this exact section against the PRE-FIX tree, and got 2/2 PASS on
# the quadratic runtime. So the section binds the runtime it means, and then
# ASSERTS the child measured that same file by inode -- a reasoned default is
# not a binding, and a binding nobody checked is not evidence.
echo "[99zc] String index/scan scales linearly (#1183)"
TOTAL=$((TOTAL + 1))
SCALE_EIGS="$PWD/${EIGS_BIN#./}"
SCALE_OUTPUT=$(EIGS="$SCALE_EIGS" bash "$TESTS_DIR/test_string_scaling.sh" 2>&1)
SCALE_RC=$?
printf '%s\n' "$SCALE_OUTPUT" | grep -E "^worst doubling ratio:" | head -1
# rc 0 is not enough: the VERDICT LINE must be present. A gate that died after
# its last successful command also exits 0, and "measured nothing" must never
# render as "measured, found healthy" (mechanical-gates §121, §11).
if [ "$SCALE_RC" -eq 0 ] && printf '%s\n' "$SCALE_OUTPUT" | grep -q "^PASS: string scan scales linearly"; then
    PASS=$((PASS + 1))
    echo "  PASS: string scan scales linearly"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: string index/scan growth is superlinear, or the gate never reached a verdict (rc=$SCALE_RC)"
    print_captured "string-scaling gate, VERBATIM" "$SCALE_OUTPUT"
fi

# The binding, VERIFIED (#1188). The child names the runtime it used on its
# own `runtime:` line; that file must be the same INODE as the binary this
# suite is testing. `-ef` rather than a string compare, because the two
# spellings legitimately differ (an absolute path against `./eigenscript`)
# while a symlink, an alias re-point or an inherited override does not change
# the spelling at all.
TOTAL=$((TOTAL + 1))
SCALE_RUNTIME=$(printf '%s\n' "$SCALE_OUTPUT" | sed -n 's/^runtime: //p' | head -1)
if [ -n "$SCALE_RUNTIME" ] && [ "$SCALE_RUNTIME" -ef "$EIGS_BIN" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: the gate measured this suite's own binary"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: the gate reported runtime '${SCALE_RUNTIME:-<none>}', which is not $EIGS_BIN — the section measured a binary other than the one under test (#1188)"
fi
echo ""

echo "[99w] Suite section labels + skip accounting (#1025, #1225)"
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/../tools/suite_label_check.sh"; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: two suite sections print the same [label] (see FAIL lines above) -- rename one"
fi
# The RESULTS line below prints `N skipped`, and the comment at that counter
# says a printed zero is a claim. Round 6 incremented it at ONE site while this
# file had ~40 lines that put a SKIP marker on stdout, so `linux / gcc` printed
# `0 skipped` under nine of them — including the former [99i] cache skip.
# Every SECTION-LEVEL skip now goes through section_skip(),
# which prints AND counts; this is the structural half, run here so the claim
# is checked on the same lane that makes it. This section runs the audit;
# tools/section_plan.sh --selftest runs its planted-fault arms separately.
# The variable is NOT named *SKIP*: this section's own consumer lines are read
# by the very matcher the audit runs, and the first version of this block
# reported ITSELF as three unaccounted emitters (mechanical-gates §24 — a
# detector must not match its own pattern in what it scans). Same reason the
# FAIL line below says "skip" in lower case.
TOTAL=$((TOTAL + 1))
SKAUD_OUT=$(bash "$TESTS_DIR/../tools/section_plan.sh" --skip-audit 2>&1); SKAUD_RC=$?
if [ "$SKAUD_RC" -eq 0 ] && grep -q '^SKIP AUDIT: .* unaccounted=0$' <<<"$SKAUD_OUT"; then
    PASS=$((PASS + 1))
    printf '%s\n' "$SKAUD_OUT" | sed 's/^/  /'
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: a skip line in this runner is neither counted nor reasoned (audit exit $SKAUD_RC)"
    printf '%s\n' "$SKAUD_OUT" | sed 's/^/      /'
fi
echo ""

# [99x] state_at key order is deterministic (#1029): the prev table is
# bucketed by interned-name ADDRESS, so the old bucket-order walk printed
# an ASLR-dependent key order and EIGS_REPLAY diverged from its own
# recording. Eight fresh processes must agree, the order must be NAME
# order, and a recording must equal its replay — tests/test_state_at_order.sh.
echo "[99x] state_at key order (#1029)"
SO_OUTPUT=$(bash "$TESTS_DIR/test_state_at_order.sh" 2>&1)
child_counts SO "$SO_OUTPUT"
TOTAL=$((TOTAL + SO_PASS + SO_FAIL))
PASS=$((PASS + SO_PASS))
FAIL=$((FAIL + SO_FAIL))
if [ "$SO_FAIL" -gt 0 ]; then
    echo "  FAIL: $SO_FAIL state_at order check(s) failed"
    child_failures "$SO_OUTPUT" | head -5
else
    echo "  PASS: all $SO_PASS state_at order checks"
fi
echo ""

# [99y] boolean env flags share one convention (#1032): non-empty and not
# "0" enables. EIGS_JIT_OFF=0 and EIGS_JIT_OFF= must leave the JIT on,
# EIGS_JIT_OFF=1 must turn it off, EIGS_JIT_STATS=0 must print nothing --
# tests/test_env_flags.sh (oracle: the JIT's own compiled= stats line).
echo "[99y] boolean env-flag convention (#1032)"
EF_OUTPUT=$(bash "$TESTS_DIR/test_env_flags.sh" 2>&1); EF_RC=$?
child_counts EF "$EF_OUTPUT"
# A nonzero exit or a run that printed no check is a failure, never "all 0".
if [ "$EF_FAIL" -eq 0 ] && { [ "$EF_RC" -ne 0 ] || [ "$EF_PASS" -eq 0 ]; }; then
    EF_FAIL=$((EF_FAIL + 1))
    EF_OUTPUT="$EF_OUTPUT
FAIL: test_env_flags.sh exited $EF_RC after $((EF_PASS + EF_FAIL - 1)) check(s)"
fi
TOTAL=$((TOTAL + EF_PASS + EF_FAIL))
PASS=$((PASS + EF_PASS))
FAIL=$((FAIL + EF_FAIL))
if [ "$EF_FAIL" -gt 0 ]; then
    echo "  FAIL: $EF_FAIL env-flag check(s) failed"
    child_failures "$EF_OUTPUT" | head -5
else
    echo "  PASS: all $EF_PASS env-flag checks"
fi
echo ""

# [99yc] jit_diff inherits each program's suite environment (#1395), rather
# than stopping fail-soft tests at the first strict-mode raise.
echo "[99yc] JIT differential suite environment (#1395)"
JDE_OUTPUT=$(bash "$TESTS_DIR/test_jit_diff_env.sh" 2>&1); JDE_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$JDE_RC" -eq 0 ] && echo "$JDE_OUTPUT" | grep -q '^PASS:'; then
    PASS=$((PASS + 1))
    echo "  PASS: jit_diff consumes the suite's per-program environment"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: jit_diff per-program environment check failed (rc=$JDE_RC)"
    print_captured "jit_diff environment check, VERBATIM" "$JDE_OUTPUT"
fi
echo ""

# [99zd] Every workflow file LOADS as YAML and has a top-level jobs: mapping
# (#1207). No PyYAML is red, not a skip.
echo "[99zd] Workflow files load as YAML (#1207)"
TOTAL=$((TOTAL + 1))
WORKFLOW_OUTPUT=$(bash "$TESTS_DIR/../tools/workflow_yaml_check.sh" 2>&1); WORKFLOW_RC=$?
if [ "$WORKFLOW_RC" -eq 0 ] \
   && grep -qE "^workflow-yaml: OK \(examined=[1-9][0-9]* file\(s\), loader=pyyaml\)\$" <<<"$WORKFLOW_OUTPUT"; then
    PASS=$((PASS + 1))
    printf '%s\n' "$WORKFLOW_OUTPUT" | grep -E '^workflow-yaml: OK'
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: workflow-yaml gate (rc=$WORKFLOW_RC); output follows"
    print_captured "workflow-yaml gate, VERBATIM" "$WORKFLOW_OUTPUT"
fi
echo ""

echo "[99z] File semantics across main/load_file/import (#1056)"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/../tools/road_diff.py" && \
   python3 "$TESTS_DIR/../tools/embed_roads.py"; then
    PASS=$((PASS + 1))
    echo "  PASS: road differential"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: road differential"
fi
echo ""

echo "[99b] Stdlib/builtin discoverability (#393)"
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/../tools/stdlib_index_check.sh"; then
    PASS=$((PASS + 1))
    echo "  PASS: every registered builtin + lib module is documented"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: undocumented builtin/module (see lines above)"
fi
echo ""

# [99s] Strict argument-guard differential (#971), --no-baseline half.
# The full tool diffs against a build of the parent commit to prove the default
# path is byte-identical; that half needs two binaries and is a pre-landing
# step, not a CI one.  What runs here is the rest, and it is not decoration:
# every converted guard must still raise under EIGS_STRICT, must raise FROM ITS
# OWN GUARD (a probe that raises elsewhere scored as coverage until this check
# existed — one probe named a builtin that does not exist and passed on
# "undefined variable"), every documented ANSWER must stay quiet, and every
# guard must have a probe. On a gfx build the same run also sweeps wrong
# containers and diffs pixel digests; any other build prints one
# "SKIP: not a gfx build" line for those halves.
# RUN ONCE, REPORT THAT RUN. The first version threw the failing run's output
# away (`>/dev/null`) and re-ran the tool to produce a diagnostic — so the
# evidence printed under a FAIL banner came from a DIFFERENT run, and if the
# failure was not deterministic the diagnostic was green. That is not a
# hypothetical: a full-suite log from 2026-09-06 shows this section printing
# "FAIL: a guard went silent..." followed by a completely clean report ending
# in "OK", which is unreadable and untriageable — the one run that knew what
# happened was discarded. Capture once; print what THAT run said.
echo "[99s] Strict argument-guard differential (#971, no-baseline half)"
TOTAL=$((TOTAL + 1))
STRICT_DIFF_OUT="$(bash "$TESTS_DIR/../tools/strict_differential.sh" --no-baseline 2>&1)"
STRICT_DIFF_RC=$?
# A non-gfx child still owes the core shape results (#2318).
if [ "$STRICT_DIFF_RC" = 0 ] && grep -qE '^  shape rows examined=[1-9][0-9]* ' <<< "$STRICT_DIFF_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: every guard raises from its own"
    echo "        guard; every answer stays quiet"
    case "$STRICT_DIFF_OUT" in *"SKIP: not a gfx build"*)
        echo "  SKIP: gfx sweep and pixel halves (not a gfx build)" ;; esac
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: strict differential failed or reported no shape rows (exit $STRICT_DIFF_RC)"
    printf '%s\n' "$STRICT_DIFF_OUT"
fi
echo ""

# [99c] Runaway-guard self-test (#651). Proves the timeout backstop inside
# check_eigs_suite (the #649 guard) actually fires AND is tallied exactly,
# cheaply (~2s), by driving a genuinely non-terminating fixture through the
# REAL check_eigs_suite with a 2s per-call budget instead of the 180s default.
#
# INVERTED EXPECTATION: for this block a guard that FIRES is the PASS. The inner
# check_eigs_suite call is expected to time out (rc=124), print its named
# timeout-failure line, add its declared count to FAIL and nothing to PASS — and
# THAT inner failure is inverted into exactly one ordinary suite PASS here.
#
# The inner call runs inside a CHILD shell (check_eigs_suite exported into it)
# so its PASS/FAIL/TOTAL mutations are isolated: the child starts them at 0 and
# echoes the deltas, we assert on those deltas, and CONVERT — the live counters
# never absorbed the inner FAIL, so instead of unwinding it we simply credit one
# self-test PASS. The child runs under the self-test's OWN outer bound (10s,
# same timeout/gtimeout binary the guard detected) so a broken/removed guard
# converts to a clean, counted self-test FAILURE within that bound rather than
# hanging the whole suite. Tally exactness is load-bearing: a guard that fires
# but miscounts (inner FAIL delta != declared count, or PASS delta != 0) makes
# this self-test FAIL.
echo "[99c] Runaway guard self-test (#651)"
TOTAL=$((TOTAL + 1))
SELFTEST_FIXTURE="_runaway_guard_selftest.eigs"
SELFTEST_NAME="runaway guard fires and is tallied as a timeout failure"
SELFTEST_COUNT=1
# Reuse the guard's own detection: EIGS_TMO is "" exactly when neither timeout
# nor gtimeout exists (the guard itself then degrades to no-wrapper), so the
# self-test degrades identically — a named SKIP counted as a pass, never a
# false failure. Otherwise take the guard's binary (timeout|gtimeout).
SELFTEST_TMO="${EIGS_TMO%% *}"
if [ -z "$SELFTEST_TMO" ]; then
    # Round 6 counted this as a pass; the section's only check did not run.
    TOTAL=$((TOTAL - 1))
    section_skip "no timeout/gtimeout on PATH — guard and self-test both degrade to no-wrapper"
else
    # Export the real guard machinery into the child shell, drive the fixture
    # with a 2s inner budget under a 10s outer bound (-k 3: SIGKILL 3s after
    # SIGTERM if the runaway ignores TERM). GNU/BSD timeout put the command in
    # its own process group and signal the whole group, so a hung eigenscript
    # grandchild is killed too — no orphan.
    export -f check_eigs_suite rc_ok lsan_classify lsan_classify_name
    SELFTEST_OUT=$( "$SELFTEST_TMO" -k 3 10 \
        env EIGS_TEST_TIMEOUT=2 EIGS_TMO="$SELFTEST_TMO 2" \
        bash -c '
            . "$EIGS_TEST_DIR/suite_program_env.sh" || exit 1
            PASS=0; FAIL=0; TOTAL=0; LEAKED=0
            check_eigs_suite "$1" "$2" "__SELFTEST_MARKER_NEVER_PRINTED__"
            echo "SELFTEST_DELTAS PASS=$PASS FAIL=$FAIL TOTAL=$TOTAL"
        ' _ "$SELFTEST_NAME" "$SELFTEST_FIXTURE" 2>&1 )
    SELFTEST_ORC=$?
    export -fn check_eigs_suite rc_ok lsan_classify lsan_classify_name
    if [ "$SELFTEST_ORC" = "124" ]; then
        # Outer bound tripped: the inner guard never fired, the runaway ran
        # unbounded, our own bound caught it. Broken/missing guard — clean FAIL.
        FAIL=$((FAIL + 1))
        echo "  FAIL: runaway not caught within the 10s outer bound (rc=124) — guard broken/removed; the suite would hang without it"
    else
        # Read the inner tally deltas the real check_eigs_suite produced.
        selftest_deltas=$(printf '%s\n' "$SELFTEST_OUT" | grep '^SELFTEST_DELTAS ' | tail -1)
        inner_pass=$(printf '%s\n' "$selftest_deltas" | sed -n 's/.*PASS=\([0-9]*\).*/\1/p')
        inner_fail=$(printf '%s\n' "$selftest_deltas" | sed -n 's/.*FAIL=\([0-9-]*\).*/\1/p')
        # Assert ALL of: named timeout-failure line carrying the block name +
        # "timed out after 2s" shape + the fixture filename (one line); inner
        # FAIL delta EXACTLY the declared count; inner PASS delta exactly 0.
        if printf '%s\n' "$SELFTEST_OUT" \
             | grep -qE "FAIL: $SELFTEST_NAME \(timed out after 2s .* runaway in $SELFTEST_FIXTURE\)" \
           && [ "$inner_fail" = "$SELFTEST_COUNT" ] && [ "$inner_pass" = "0" ]; then
            PASS=$((PASS + 1))
            echo "  PASS: guard fired (rc=124), named timeout failure for $SELFTEST_FIXTURE, FAIL+=$SELFTEST_COUNT / PASS+=0 — inverted to one self-test PASS"
        else
            FAIL=$((FAIL + 1))
            echo "  FAIL: guard self-test — expected named 2s-timeout failure for $SELFTEST_FIXTURE with inner FAIL delta=$SELFTEST_COUNT / PASS delta=0; got FAIL delta='$inner_fail' PASS delta='$inner_pass'"
            printf '%s\n' "$SELFTEST_OUT" | grep -iE 'FAIL|SELFTEST_DELTAS' | head -5 | sed 's/^/      /'
        fi
    fi
fi
echo ""

# [99e] SIGUSR1 live observer dump (#660) — the only suite check that drives
# a signal against a live process from OUTSIDE: spawn a long-running
# program, kill -USR1, assert the stderr dump's row shape (incl. `when=`
# assign counts distinguishing a fresh when=1 per-call binding from a
# settled one) and that the program completes normally afterward — once
# single-threaded, once with a spawned task live. Synchronization inside is
# on observable state (READY/DONE markers), never sleeps — see
# tests/test_sigusr1_dump.sh.
echo "[99e] SIGUSR1 observer dump (#660)"
OD_OUTPUT=$(bash "$TESTS_DIR/test_sigusr1_dump.sh" 2>&1); OD_RC=$?
. "$TESTS_DIR/sigusr1_support.sh"
if OD_REASON=$(sigusr1_result_check "$OD_OUTPUT" "$OD_RC" 2>&1); then
    OD_PASS=$(printf '%s\n' "$OD_OUTPUT" | grep -c '^PASS: ' || true)
    TOTAL=$((TOTAL + OD_PASS)); PASS=$((PASS + OD_PASS))
    echo "  PASS: all $OD_PASS SIGUSR1 dump checks"
else
    OD_PASS=$(printf '%s\n' "$OD_OUTPUT" | grep -c '^PASS: ' || true)
    OD_FAIL=$(printf '%s\n' "$OD_OUTPUT" | grep -c '^FAIL: ' || true)
    # A child that exited early, silently, or after passing assertions is one
    # explicit failure even when it supplied no FAIL marker of its own.
    [ "$OD_FAIL" -gt 0 ] || OD_FAIL=1
    TOTAL=$((TOTAL + OD_PASS + OD_FAIL)); PASS=$((PASS + OD_PASS)); FAIL=$((FAIL + OD_FAIL))
    echo "  FAIL: $OD_REASON"
    printf '%s\n' "$OD_OUTPUT"
fi
echo ""

# [99g] lint on a machine-sized file (#723). The top-level function-name
# collector wrote into a fixed 512-entry STACK array while program.count has
# been unbounded since #327 removed the fixed statement caps — a
# stack-buffer-overflow driven purely by input length, reachable both via
# `--lint` and via the LSP's lint_collect (so opening a generated file in an
# editor corrupted the language server's stack). 512+ top-level defines is an
# ordinary size for generated EigenScript. Generated at test time.
echo "[99g] Lint Scales Past 512 Top-Level Defines (#723)"
LNT_FILE=$(mktemp /tmp/eigs_lint723_XXXX.eigs)
python3 -c "
print('\n'.join('define f%d() as:\n    return %d' % (i, i) for i in range(600)))" > "$LNT_FILE"
LNT_OUTPUT=$(./eigenscript --lint "$LNT_FILE" </dev/null 2>&1); LNT_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$LNT_RC" -eq 0 ] \
   && ! echo "$LNT_OUTPUT" | grep -qi "AddressSanitizer\|runtime error:\|out of bounds"; then
    PASS=$((PASS + 1))
    echo "  PASS: 600 top-level defines lint cleanly (was a stack-buffer-overflow)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: lint on 600 defines (rc=$LNT_RC)"
    echo "$LNT_OUTPUT" | head -5
fi
rm -f "$LNT_FILE"
echo ""

# [99f] try-handler pairing (#726). The per-frame handler stack is 8 deep; past
# it TRY_BEGIN registered nothing while its TRY_END still popped, so every later
# raise in the frame took the WRONG catch with no diagnostic at all. Now a
# compile error. Second check: `return` from inside a try leaked the PROCESS
# global g_try_depth, and rt_error's `g_try_depth == 0` gate then swallowed the
# message of every later uncaught error — a silent exit-1 with empty output.
echo "[99f] Try-Handler Pairing (#726)"
TRY_DIR=$(mktemp -d /tmp/eigs_try726_XXXX)

python3 -c "
n = 9
L = []
for i in range(n):
    L.append('    '*i + 'try:')
    L.append('    '*(i+1) + 'q%d is %d' % (i, i))
L.append('    '*n + 'throw of \"boom\"')
for i in range(n-1, -1, -1):
    L.append('    '*i + 'catch e%d:' % i)
    L.append('    '*(i+1) + 'print of \"CAUGHT-AT-DEPTH-%d\"' % i)
print('\n'.join(L))" > "$TRY_DIR/deep.eigs"

T9_OUTPUT=$(./eigenscript "$TRY_DIR/deep.eigs" </dev/null 2>&1); T9_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$T9_RC" "$T9_OUTPUT" \
   && echo "$T9_OUTPUT" | grep -q "nested more than 8 deep" \
   && ! echo "$T9_OUTPUT" | grep -q "CAUGHT-AT-DEPTH"; then
    PASS=$((PASS + 1))
    echo "  PASS: 9-deep try is a compile error (was: caught at depth 7, silently)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: 9-deep try nesting (rc=$T9_RC)"
    echo "$T9_OUTPUT" | head -3
fi

# `return` inside a try, then an uncaught error: the diagnostic must survive.
cat > "$TRY_DIR/ret.eigs" <<'RETEOF'
define f() as:
    try:
        return 1
    catch e:
        return 2
print of (f of [])
x is no_such_variable_at_all
RETEOF
TR_OUTPUT=$(./eigenscript "$TRY_DIR/ret.eigs" </dev/null 2>&1); TR_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$TR_RC" "$TR_OUTPUT" && echo "$TR_OUTPUT" | grep -q "undefined variable"; then
    PASS=$((PASS + 1))
    echo "  PASS: uncaught error after a return-from-try still reports (was silent)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: return-from-try swallowed the uncaught diagnostic (rc=$TR_RC)"
    echo "$TR_OUTPUT" | head -3
fi

# Same suppression via a task killed while suspended INSIDE a try: its frames
# never run their TRY_ENDs, and g_try_depth is a process global, not per-task.
cat > "$TRY_DIR/kill.eigs" <<'KILLEOF'
define worker() as:
    try:
        task_yield of null
        task_yield of null
    catch e:
        print of "worker caught"

w is task_spawn of worker
task_yield of null
task_kill of w
x is no_such_variable_at_all
KILLEOF
TK_OUTPUT=$(./eigenscript "$TRY_DIR/kill.eigs" </dev/null 2>&1); TK_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$TK_RC" "$TK_OUTPUT" && echo "$TK_OUTPUT" | grep -q "undefined variable"; then
    PASS=$((PASS + 1))
    echo "  PASS: uncaught error after killing a task suspended in a try still reports"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: killed-in-try task swallowed the uncaught diagnostic (rc=$TK_RC)"
    echo "$TK_OUTPUT" | head -3
fi
rm -rf "$TRY_DIR"
echo ""

# [99h] loop-env pairing on `continue` (#722). AST_BREAK emitted OP_LOOP_ENV_END
# before its jump when the loop allocated a per-iteration env; AST_CONTINUE
# emitted only the back-jump, so the iteration's env was never torn down. The
# loop variable then outlived its loop, and — the silent consequence — a module
# whose top-level loop contains a `continue` executed everything after that loop
# in the leaked loop env instead of the module env, so those definitions never
# reached the export dict. The import still reported success.
echo "[99h] Loop-Env Pairing on continue (#722)"
CONT_DIR=$(mktemp -d /tmp/eigs_cont722_XXXX)

# A per-iteration env exists only when something captures the loop var, so the
# closure in the body is load-bearing: without it the loop takes the env-skip
# path and the bug does not reproduce.
cat > "$CONT_DIR/escape.eigs" <<'ESCEOF'
fs is []
for i in [1, 2, 3]:
    if i == 2:
        continue
    append of [fs, (x) => x + i]
print of "loop done"
print of i
ESCEOF
CE_OUTPUT=$(./eigenscript "$CONT_DIR/escape.eigs" </dev/null 2>&1); CE_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$CE_RC" "$CE_OUTPUT" && echo "$CE_OUTPUT" | grep -q "undefined variable 'i'"; then
    PASS=$((PASS + 1))
    echo "  PASS: loop var does not outlive a loop containing continue"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: loop var escaped its loop after continue (rc=$CE_RC)"
    echo "$CE_OUTPUT" | head -3
fi

# The severe shape: definitions after such a loop must still be exported.
cat > "$CONT_DIR/mymod.eigs" <<'MODEOF'
for i in [1, 2, 3]:
    if i == 2:
        continue
    f is (x) => x + i

define exported_after() as:
    return 42
MODEOF
cat > "$CONT_DIR/usemod.eigs" <<'USEEOF'
import mymod
print of (mymod.exported_after of [])
USEEOF
CM_OUTPUT=$(./eigenscript "$CONT_DIR/usemod.eigs" </dev/null 2>&1); CM_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 0 "$CM_RC" "$CM_OUTPUT" && echo "$CM_OUTPUT" | grep -q "^42$"; then
    PASS=$((PASS + 1))
    echo "  PASS: module exports after a continue-loop survive (was: silently dropped)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: module export dropped after a loop containing continue (rc=$CM_RC)"
    echo "$CM_OUTPUT" | head -3
fi

# continue in a while-loop must NOT emit the cleanup — while-loops allocate no
# per-iteration env, so an unguarded OP_LOOP_ENV_END would tear down the
# surrounding (often global) env. Guards the fix against over-application.
cat > "$CONT_DIR/whileloop.eigs" <<'WHEOF'
n is 0
total is 0
loop while n < 5:
    n is n + 1
    if n == 3:
        continue
    total is total + n
print of total
WHEOF
CW_OUTPUT=$(./eigenscript "$CONT_DIR/whileloop.eigs" </dev/null 2>&1); CW_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 0 "$CW_RC" "$CW_OUTPUT" && echo "$CW_OUTPUT" | grep -q "^12$"; then
    PASS=$((PASS + 1))
    echo "  PASS: continue in a while-loop leaves the surrounding env intact"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: while-loop continue regressed (rc=$CW_RC, want 12)"
    echo "$CW_OUTPUT" | head -3
fi

rm -rf "$CONT_DIR"
echo ""

# [99j] Discarded interrogative is a compile error (#869). `what is 42` reads
# as an assignment, parses as a question about the literal 42, and used to run
# to completion at rc=0 with no diagnostic — the statement's entire effect was
# discarded. Only lint caught it. The check keys on the DISCARD, so the REPL
# and `eval` (whose last statement IS the result) must keep answering.
echo "[99j] Discarded interrogative (#869)"
SK_DIR=$(mktemp -d /tmp/eigs_sk869_XXXX)
printf 'what is 42\nprint of "still alive"\ncount is 1\nwhere is count\nprint of (str of count)\n' > "$SK_DIR/discard.eigs"
SK_OUT=$(./eigenscript "$SK_DIR/discard.eigs" 2>&1); SK_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 1 "$SK_RC" "$SK_OUT" && echo "$SK_OUT" | grep -q "'what is ...' is an interrogative" \
   && echo "$SK_OUT" | grep -q "'where is ...' is an interrogative" \
   && ! echo "$SK_OUT" | grep -q "still alive"; then
    PASS=$((PASS + 1))
    echo "  PASS: a discarded interrogative aborts before the program runs (was: silent, rc=0)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: discarded interrogative should be a compile error (rc=$SK_RC)"
    echo "$SK_OUT" | head -5
fi

# The REPL's last statement IS the result, so an interrogative there answers.
SK_REPL=$(printf 'x is 5\nwhat is x\n' | ./eigenscript 2>&1); SK_REPL_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 0 "$SK_REPL_RC" "$SK_REPL" && echo "$SK_REPL" | grep -q "=> 5" && ! echo "$SK_REPL" | grep -q "Compile error"; then
    PASS=$((PASS + 1))
    echo "  PASS: the REPL still answers 'what is x'"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: the REPL must still answer an interrogative"
    echo "$SK_REPL" | head -5
fi

# Same for `eval`, and for an interrogative used inside an expression.
printf 'z is 3\nprint of (str of (eval of "what is z"))\nprint of (str of (what is z))\n' > "$SK_DIR/live.eigs"
SK_LIVE=$(./eigenscript "$SK_DIR/live.eigs" 2>&1); SK_LIVE_RC=$?
TOTAL=$((TOTAL + 1))
if rc_expect 0 "$SK_LIVE_RC" "$SK_LIVE" && [ "$(echo "$SK_LIVE" | head -1)" = "3" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: eval and expression-position interrogatives are untouched"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: eval / expression interrogatives must keep working (rc=$SK_LIVE_RC)"
    echo "$SK_LIVE" | head -5
fi
rm -rf "$SK_DIR"
# [99k] CRLF source files (#880). EigenScript could not read one AT ALL —
# `eigenscript win.eigs` died with "unexpected character" on every line — which
# is also why the language server was useless on any document a Windows editor
# saved: fixing the JSON-RPC unescaper only got the CR as far as the lexer,
# which then rejected it.
echo "[99k] CRLF source files (#880)"
CR_DIR=$(mktemp -d /tmp/eigs_crlf880_XXXX)
printf 'a is 1\r\n\r\nif a > 0:\r\n    print of "crlf works"\r\n' > "$CR_DIR/win.eigs"
CR_OUT=$(./eigenscript "$CR_DIR/win.eigs" 2>&1); CR_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$CR_RC" -eq 0 ] && [ "$CR_OUT" = "crlf works" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: a CRLF source file runs (was: 'unexpected character' on every line)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: CRLF source file should run (rc=$CR_RC out=$CR_OUT)"
fi

# A CR inside a string LITERAL is data, not a line ending, and must survive.
printf 'lit is "a\rb"\r\nprint of (str of (len of lit))\r\n' > "$CR_DIR/lit.eigs"
CR_LIT=$(./eigenscript "$CR_DIR/lit.eigs" 2>&1); CR_LIT_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$CR_LIT_RC" -eq 0 ] && [ "$CR_LIT" = "3" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: a CR inside a string literal is preserved as data"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: CR inside a string literal must be preserved (rc=$CR_LIT_RC out=$CR_LIT)"
fi

# LF files must be byte-for-byte unaffected.
printf 'a is 1\n\nif a > 0:\n    print of "lf works"\n' > "$CR_DIR/lf.eigs"
CR_LF=$(./eigenscript "$CR_DIR/lf.eigs" 2>&1); CR_LF_RC=$?
TOTAL=$((TOTAL + 1))
if [ "$CR_LF_RC" -eq 0 ] && [ "$CR_LF" = "lf works" ]; then
    PASS=$((PASS + 1))
    echo "  PASS: LF sources are unaffected"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: LF sources must be unaffected (rc=$CR_LF_RC out=$CR_LF)"
fi
rm -rf "$CR_DIR"
echo ""

# [99n2] handle_table_drain declaration-comment drift gate (#1400). The body
# owns the list: derive its HANDLE_* passes and require the public declaration
# comment to name exactly that population.
echo "[99n2] handle-table drain comment drift gate (#1400)"
TOTAL=$((TOTAL + 1))
HD_OUT=$(python3 "$TESTS_DIR/test_handle_drain_comment.py" 2>&1); HD_RC=$?
if [ "$HD_RC" -eq 0 ]; then
    PASS=$((PASS + 1))
    echo "  PASS: handle-table drain comment matches the implementation"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: handle-table drain comment drifted (exit $HD_RC)"
    echo "$HD_OUT" | sed -n '1,8p'
fi
echo ""

# [99n] VM operand-width comment drift gate (#958).  The checker derives each
# `kind` width from vm.c's uintN_t/read_uN decoder and confirms chunk.c's shared
# VR_RAW verifier table carries the same operand.  Its self-test plants a third
# mismatch so the gate cannot pass merely because the two reported comments
# happen to be present.
echo "[99n] VM operand-width comment drift gate (#958)"
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/../tools/vm_operand_width_check.sh"; then
    PASS=$((PASS + 1))
    echo "  PASS: VM kind comments match decoder/verifier widths"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: vm.h kind-width comments drift from vm.c/chunk.c"
    bash "$TESTS_DIR/../tools/vm_operand_width_check.sh" 2>&1 | sed -n '1,8p'
fi
echo ""

# [99t] Observer-classification marker gate (#972).  Every opcode in the OpCode
# enum must carry exactly one obs:READS / obs:WRITES / obs:DIAG / obs:NONE
# marker, recorded by a human who read the handler.  Five attempts to DERIVE
# that classification from the C are on #972 and all five were confidently
# wrong — twice silently empty, once silently universal — so the gate does not
# classify anything; it fails on any opcode with no verdict, which is a loud
# unanswered question at the moment an opcode is added.  This matters because
# the liveness elision it feeds fails silently and totally: an unlisted reader
# means a program gates its own bookkeeping off and then answers "equilibrium"
# forever.  The self-test runs eleven mutations, each witnessed by exactly one
# fixture (verified by neutering each check in a copy of the gate).
echo "[99t] Observer-classification marker gate (#972)"
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/../tools/obs_marker_check.sh"; then
    PASS=$((PASS + 1))
    echo "  PASS: every opcode carries an observer classification"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: an opcode is unclassified"
    bash "$TESTS_DIR/../tools/obs_marker_check.sh" 2>&1 | sed -n '1,10p'
fi
echo ""

# [99m] Lint archive symbol-collision gate (#917, hole closed by #922).
# The #917 split turned lint's json_escape helper into an external symbol and
# broke the static-library route for any embedder with its own json_escape.
# The gate links a probe + a colliding host definition against an archive of
# BOTH lint TUs; #922 found it was compiling lint.c only, so the fault planted
# in lint_host.c — the TU that actually carries the helper — went undetected.
# It was also never invoked from anywhere: a gate nobody runs is not a gate.
echo "[99m] lint archive symbol-collision gate (#917/#922)"
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/test_lint_linkage.sh" >/dev/null 2>&1; then
    PASS=$((PASS + 1))
    echo "  PASS: lint archive keeps json escaping internal in both lint TUs"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: the lint archive exports a colliding json_escape symbol"
    bash "$TESTS_DIR/test_lint_linkage.sh" 2>&1 | tail -5
fi
echo ""

# [99i] Shared warning-error flags: source-text drift check.
echo "[99i] shared warning-error flags"
TOTAL=$((TOTAL + 1))
werror_audit_rc=0
bash "$TESTS_DIR/../tools/werror_switch_check.sh" || werror_audit_rc=$?
if [ "$werror_audit_rc" -eq 0 ]; then
    PASS=$((PASS + 1))
    echo "  PASS: one warning-error home; compile invocations reference it"
else
    FAIL=$((FAIL + 1))
    if [ "$werror_audit_rc" -ne 0 ]; then
        echo "  FAIL: warning-error flag check (exit $werror_audit_rc; see lines above)"
    fi
fi
echo ""

# [99i2] Core -> extension boundary (#744). The core must not include an
# extension's PRIVATE header. `ext_db_internal.h` pulls <libpq-fe.h>, so a
# core TU that includes it for one declaration makes the core unbuildable
# without PostgreSQL headers wherever EIGENSCRIPT_EXT_DB=1 — and the only
# target that compiles that combination is `make full`, which needs libpq to
# build at all, so nothing in the suite could see it. Two legs: a structural
# scan (core TUs from the Makefile's SOURCES, ext headers from the tree,
# exemptions checked in both directions) and an executable -fsyntax-only
# probe with every extension ON and <libpq-fe.h> POISONED, which is what
# keeps the probe honest on a box that HAS libpq.
echo "[99i2] Core/extension include boundary (#744)"
TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/../tools/core_ext_boundary_check.sh" >/dev/null; then
    PASS=$((PASS + 1))
    echo "  PASS: no core -> extension-private include edge"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: a core TU includes an extension private header"
    bash "$TESTS_DIR/../tools/core_ext_boundary_check.sh" 2>&1 | head -8
fi
echo ""

# [99o] Child-script exit-status accounting (#988). Two halves: the static
# gate proves the mechanism is present and unbypassable, the behavioural test
# proves it actually fails a section for each of the three modes the issue
# reproduced (139 / 127 / 1). The check COUNT is pinned rather than tested for
# ">0": "at least one check passed" is satisfied by a gate reduced to a single
# echo, and both halves here can shrink without a source edit.
echo "[99o] child-script exit-status accounting (#988)"
TOTAL=$((TOTAL + 1))
CEXIT_OUT=$(bash "$TESTS_DIR/test_child_exit.sh" 2>&1); CEXIT_RC=$?
CEXIT_COUNT=$(printf '%s\n' "$CEXIT_OUT" | grep -c "^  PASS:" || true)
CEXIT_AUDIT=$(bash "$TESTS_DIR/../tools/child_exit_check.sh" 2>&1); CEXIT_AUDIT_RC=$?
if [ "$CEXIT_AUDIT_RC" -eq 0 ] && grep -q '^child-skip: sites=[1-9]' <<< "$CEXIT_AUDIT" \
   && [ "$CEXIT_RC" -eq 0 ] && child_plan_ok "$CEXIT_OUT" "$CEXIT_RC" "^  PASS:" "^  FAIL:"; then
    PASS=$((PASS + 1))
    echo "  PASS: child .sh exit statuses are accounted for ($CEXIT_COUNT behavioural checks)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: child-exit accounting is broken, bypassed, or shrank (rc=$CEXIT_RC, checks=${CEXIT_COUNT:-none}, plan ${CHILD_PLAN:-missing}: ${CHILD_PLAN_ERROR:-unknown})"
    printf '%s\n' "$CEXIT_OUT" | grep -E 'FAIL|BROKEN' | head -5 | sed 's/^/      /'
    printf '%s\n' "$CEXIT_AUDIT" | tail -12 | sed 's/^/      /'
fi
echo ""

# [99aa] No pipeline decides a verdict under pipefail (#1122; mechanism #1120).
# `printf '%s' "$s" | grep -q "$pat"` under `set -o pipefail` is a race: grep -q
# exits on the first match and closes the read end, the still-writing printf
# takes SIGPIPE and exits 141, and pipefail reports the PIPELINE as 141 — a
# failed match — while grep matched. The test then goes red printing the very
# bytes it says are missing. This gate is static: it scans every .sh that
# enables pipefail and fails on any early-exiting reader at the end of a pipe
# whose STATUS picks a branch. File-reading greps, `grep -c`, `grep -vxF -f`
# and diagnostic `| head` are left alone. This runner does not set pipefail,
# so its own `| grep -q` sites are not subjects.
#
echo "[99aa] pipefail verdict-pipeline gate (#1122)"
TOTAL=$((TOTAL + 1))
pfv_audit_out=$(bash "$TESTS_DIR/../tools/pipefail_verdict_check.sh" 2>&1); pfv_audit_rc=$?
if [ "$pfv_audit_rc" -eq 0 ]; then
    PASS=$((PASS + 1))
    printf '%s\n' "$pfv_audit_out"
else
    FAIL=$((FAIL + 1))
    if [ "$pfv_audit_rc" -ne 0 ]; then
        echo "  FAIL: a pipefail script decides a verdict with a pipeline (audit exit $pfv_audit_rc):"
        printf '%s\n' "$pfv_audit_out" | sed 's/^/      /'
    fi
fi
echo ""

# [99ac] PERFORMANCE.md's observer figures are generated from the checked-in
# Callgrind n=5-per-arm results for both ordinary and conservative gates (#1206),
# rather than a second hand-maintained
# copy. The self-test changes both a raw measurement and the local regression
# baseline independently and proves the checker goes red for either drift.
echo "[99ac] generated observer performance documentation (#1206)"
TOTAL=$((TOTAL + 1))
perf_docs_out=$(python3 "$TESTS_DIR/../tools/performance_observer_docs.py" --selftest 2>&1); perf_docs_rc=$?
if [ "$perf_docs_rc" -eq 0 ]; then
    PASS=$((PASS + 1)); printf '%s\n' "$perf_docs_out" | sed 's/^/  /'
else
    FAIL=$((FAIL + 1)); echo "  FAIL: generated observer performance documentation (rc=$perf_docs_rc)"
    printf '%s\n' "$perf_docs_out" | sed 's/^/      /'
fi
echo ""

# Section fragments are sourced by byte-sorted pathname. This marker is also
# expanded by tools/runner_text.sh so static gates inspect exactly what runs.
# EIGS_SECTION_FRAGMENTS
__eigs_old_lc_all=${LC_ALL-}; LC_ALL=C
for __eigs_section_file in "$TESTS_DIR"/sections/*.sh; do
    [ -f "$__eigs_section_file" ] || continue
    # Unchecked on purpose (#2303): under `. f || exit 1` every statement of f
    # is in a checked context, and bash >= 4 then never runs the ERR trap.
    __EIGS_SOURCING_FRAGMENT=1
    set -T
    . "$__eigs_section_file"
    __eigs_section_rc=$?
    set +T
    __EIGS_SOURCING_FRAGMENT=0
    if [ "$__eigs_section_rc" -ne 0 ]; then
        builtin printf '  FAIL: %s returned %s; the suite stops here\n' "${__eigs_section_file##*/}" "$__eigs_section_rc"
        exit 1
    fi
done
if [ -n "$__eigs_old_lc_all" ]; then LC_ALL=$__eigs_old_lc_all; else unset LC_ALL; fi
unset __eigs_old_lc_all __eigs_section_file __eigs_section_rc
# EIGS_SECTION_FRAGMENTS_END

# [99p] Child-script exit-status ledger (#988). The synthetic FAIL: markers
# emitted by the `bash` wrapper already fail each affected section; this is the
# roster, so a reader sees WHICH children died rather than inferring it from
# scattered section output, and so a child whose section never greps for FAIL:
# still fails the suite. Prints the roster even when empty — "0 children" is a
# measurement, and a block that only appears on failure is indistinguishable
# from a block that stopped running.
echo "[99p] Child-script exit-status ledger (#988)"
TOTAL=$((TOTAL + 1))
CHILD_BAD_COUNT=0
[ -s "$CHILD_LEDGER" ] && CHILD_BAD_COUNT=$(wc -l < "$CHILD_LEDGER" | tr -d ' ')
if [ "$CHILD_BAD_COUNT" -eq 0 ]; then
    PASS=$((PASS + 1))
    echo "  PASS: every child .sh test ran to completion (0 unaccounted exits)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: $CHILD_BAD_COUNT child .sh invocation(s) did not produce a trustworthy result:"
    # A vacuous row is NOT a nonzero exit — the child exited 0 and measured
    # nothing. Reporting it under "exited nonzero" sends the reader looking
    # for a crash that never happened.
    while IFS=$'\t' read -r __crc __cpath; do
        if [ "$__crc" = "skip" ]; then
            echo "      ${__cpath##*/} -> unapproved child skip"
        elif [ "$__crc" = "vacuous" ]; then
            echo "      ${__cpath##*/} -> exited 0 but reported no checks"
        else
            echo "      ${__cpath##*/} -> exit $__crc"
        fi
    done < "$CHILD_LEDGER"
fi
rm -f "$CHILD_LEDGER"
echo ""

# Final guard (#681): if the binary changed during the last block, results are invalid.
check_binary_fingerprint

# Close the timer on the final selected section before shared epilogue checks
# add outcomes of their own (#1589).
__eigs_section_close

# A tolerated report is not merely counted: its section identity must match the
# reviewed, justified baseline. This belongs to the shared epilogue so every
# section-plan run enforces the policy too (#1725).
if ! "$TESTS_DIR/../tools/lsan_baseline_check.sh" "$TOLERATED_LSAN_REPORTS"; then
    FAIL=$((FAIL + 1)); TOTAL=$((TOTAL + 1))
else
    PASS=$((PASS + 1)); TOTAL=$((TOTAL + 1))
fi
rm -f "$TOLERATED_LSAN_REPORTS"

if [ "$SECTION_OUTCOME_VIOLATIONS" -ne 0 ]; then
    echo "  FAIL: $SECTION_OUTCOME_VIOLATIONS started section(s) reported no assertion or section-level skip"
    exit 1
fi

# #1430: each counted outcome owns a total slot. A mismatched denominator
# must fail even when every test passed; it used to print PASS > TOTAL.
if [ "$TOTAL" -ne "$((PASS + FAIL))" ]; then
    echo "  FAIL: suite result counters disagree (PASS=$PASS FAIL=$FAIL TOTAL=$TOTAL)"
    exit 1
fi

# A run that asserted NOTHING must not be green (#1160 round 2). The plan-level
# refusal catches "this variant selected zero sections"; this catches the other
# half — a plan whose every selected section SKIPPED at run time still printed
# "RESULTS: 0/0 passed, 0 failed" and exited 0, which reads exactly like a
# clean run. Unconditional, not plan-only: a FULL suite with zero assertions is
# never right either.
if [ "$TOTAL" -le 0 ]; then
    echo "============================================"
    echo "  FAIL: this run executed ZERO assertions (TOTAL=0)."
    echo "  A suite — or a section plan — that measured nothing is a harness"
    echo "  failure, not a pass (#1160)."
    echo "============================================"
    exit 1
fi

echo "============================================"
echo "  RESULTS: $PASS/$TOTAL passed, $FAIL failed, $SKIPPED skipped"
if [ "$LEAKED" -gt 0 ]; then
    echo "  NOTE: $LEAKED test program(s) exited nonzero on LeakSanitizer"
fi
echo "============================================"

if [ "$FAIL" -gt 0 ]; then
    exit 1
fi
