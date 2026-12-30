#!/usr/bin/env bash
# [99e] SIGUSR1 live observer dump (#660) — drive the signal against a LIVE
# process from outside, assert the dump's shape (incl. `when=` assign
# counts), and require the program to continue and exit normally.
#
# Synchronization is on OBSERVABLE STATE only (the #604 proc_stream rule: a
# spin loop only hopes the child was scheduled in time): the child prints a
# READY marker to stdout (builtin_print fflushes) once inside its long loop;
# we poll for that line, then `kill -USR1`. The dump's own "# end dump"
# trailer on stderr acknowledges the safepoint fired. Then we release the
# child through a SENTINEL FILE and require the DONE marker + exit 0.
# If the first dump arms observation, a separate ARM file is created only
# after that dump's trailer. The child sees it, performs 5000 further loop
# assignments, and prints POST_ARM_READY before we send the second signal.
#
# The sentinel is load-bearing, and the reason is worth keeping. The child's
# loop used to be bounded by a fixed iteration count (2,000,000) chosen so the
# child would still be alive when the signal landed — an iteration count is a
# TIME assumption wearing a counter's clothes, and it contradicted the
# observable-state rule this header states. #972 (hoisting the observer gate
# ahead of the observe helpers) made this exact loop 1.9x faster — measured
# 244ms -> 131ms for the whole fixture — and the child began exiting before
# the harness could signal it: 5 checks failed in the integrated tree while
# every branch was green on its own, and it still passed 5/5 standalone at
# low load. The loop is now bounded by a file the HARNESS creates once it has
# what it needs, with a large finite cap so a dead harness cannot hang the
# suite. A future speedup cannot re-introduce the race.
#
# Subtest 1 (single thread): the entire wait runs INSIDE one train() call,
# so the dump deterministically catches a live frame: module-scope
# step_count must show a large `when` (settled, long-lived) while the
# per-call parameter n shows when=1 (fresh) — the when=1-vs-settled
# distinction the issue calls this feature's silent-tolerance failure when
# the assign count is missing.
#
# Subtest 2 (spawned task): same module-row assertions while a worker churns
# module-env reads concurrently (exercises the #607 module-env lock the dump
# holds under MT). Whichever thread observes the flag performs the dump, so
# only module-scope rows are asserted here. Under LeakSanitizer the known
# spawn-thread leak shapes are tolerated exactly like the main runner's
# rc_ok (pass + note); AddressSanitizer/UBSan errors never are.

set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
EIGS="$TESTS_DIR/../src/eigenscript"
. "$TESTS_DIR/sigusr1_support.sh"

FIX1=/tmp/eigs_sigusr1_a_$$.eigs
FIX2=/tmp/eigs_sigusr1_b_$$.eigs
# Release files: the child polls for these and winds down once the harness has
# collected its dumps (see the header).
SENT1=/tmp/eigs_sigusr1_a_$$.go
ARM1=/tmp/eigs_sigusr1_a_$$.arm
ARM2=/tmp/eigs_sigusr1_b_$$.arm
SENT2=/tmp/eigs_sigusr1_b_$$.go
OUT1=/tmp/eigs_sigusr1_a_$$.out
ERR1=/tmp/eigs_sigusr1_a_$$.err
OUT2=/tmp/eigs_sigusr1_b_$$.out
ERR2=/tmp/eigs_sigusr1_b_$$.err
PIDS=""

cleanup() {
    local status=$?
    trap '' INT TERM HUP
    trap - EXIT
    for p in $PIDS; do
        sigusr1_stop "$p" || status=1
    done
    rm -f "$FIX1" "$FIX2" "$OUT1" "$ERR1" "$OUT2" "$ERR2" "$SENT1" "$SENT2" "$ARM1" "$ARM2" "$FIX1.bak" "$FIX2.bak"
    exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
trap 'exit 129' HUP

FAILED=0
pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; FAILED=1; }

# poll_file <file> <pattern> <tenths> — wait up to <tenths>/10 seconds for
# grep -qE <pattern> <file> to succeed (observable-state barrier).
poll_file() {
    local f=$1 pat=$2 tenths=$3 i
    for i in $(seq 1 "$tenths"); do
        grep -qE "$pat" "$f" 2>/dev/null && return 0
        sleep 0.1
    done
    return 1
}

cat > "$FIX1" <<'EOF'
step_count is 0
epsilon is 1.0
define train(n) as:
    loss is 5.0
    scale is 0.999
    post_arm_samples is -1
    loop while step_count < n:
        step_count is step_count + 1
        loss is loss * scale + 0.001
        epsilon is epsilon * 0.99999
        if post_arm_samples < 0:
            if file_exists of "@ARM1@":
                post_arm_samples is 0
        else:
            if post_arm_samples < 5000:
                post_arm_samples is post_arm_samples + 1
                if post_arm_samples == 5000:
                    print of "POST_ARM_READY"
        if step_count == 5000:
            print of "READY"
        if step_count % 200000 == 0:
            if file_exists of "@SENT1@":
                return loss
    return loss
r is train of 2000000000
print of "DONE"
EOF
sigusr1_replace_sentinel "$FIX1" "@SENT1@" "$SENT1" || exit 1
sigusr1_replace_sentinel "$FIX1" "@ARM1@" "$ARM1" || exit 1

# ---- Subtest 1: single-thread dump shape -------------------------------

# The ARM sentinel must be absent until the first gated dump acknowledges it.
rm -f "$ARM1"
EIGS_OBS_GATE_STATS=1 "$EIGS" "$FIX1" > "$OUT1" 2> "$ERR1" &
PID=$!
PIDS="$PIDS $PID"

if poll_file "$OUT1" "^READY$" 600; then
    pass "sigusr1: child reached its loop (READY barrier)"
else
    fail "sigusr1: child never printed READY (dead or hung before the loop)"
    exit 1
fi

if ! kill -USR1 "$PID" 2>/dev/null; then
    fail "sigusr1: child exited before the signal (no live process to dump)"
fi

if poll_file "$ERR1" "^# end dump$" 600; then
    pass "sigusr1: dump arrived at a loop safepoint"
else
    fail "sigusr1: no dump on stderr after SIGUSR1"
    exit 1
fi

# #915: if the observer gate is closed for this fixture (it has no observer
# surface, so it is), the FIRST dump has no trajectories to show — nothing was
# recorded before the signal. That dump must SAY so rather than print empty
# bands that read as "everything settled", and it arms observation from that
# point. A SIGUSR1 dump exists to inspect an already-running process, which is
# the one case where re-running under EIGS_OBS_FORCE=1 is not an option, so the
# capability is preserved across two signals instead of being dropped.
if grep -q "observer gate CLOSED" "$ERR1"; then
    pass "sigusr1: gated first dump declares absence of data (not equilibrium)"
    if ! grep -qE '^obs-gate-cause: live observer dump, .*\.eigs line [1-9][0-9]*$' "$ERR1"; then
        fail "sigusr1: first dump did not explain where recording began"
    fi
    # A signal arriving immediately after arming may see too few observed
    # assignments, especially under ASan. Wait for the child to acknowledge
    # 5000 actual iterations after seeing this post-dump sentinel.
    : > "$ARM1"
    if ! poll_file "$OUT1" "^POST_ARM_READY$" 600; then
        fail "sigusr1: child never completed 5000 assignments after the gate armed"
        exit 1
    fi
    # The second dump now carries real trajectories. The row assertions below
    # grep the whole file and match this dump.
    DUMPS_BEFORE=$(grep -c '^# end dump$' "$ERR1")
    kill -USR1 "$PID" 2>/dev/null || true
    for _ in $(seq 1 600); do
        [ "$(grep -c '^# end dump$' "$ERR1")" -gt "$DUMPS_BEFORE" ] && break
        sleep 0.1
    done
    if [ "$(grep -c '^# end dump$' "$ERR1")" -gt "$DUMPS_BEFORE" ]; then
        pass "sigusr1: second dump arrived after the gate armed"
    else
        fail "sigusr1: no second dump after the gate armed"
    exit 1
    fi
fi

# Row shape: numeric name | value | when=<assigns> | delta=<step> | word.
# when must have 4+ digits: READY follows 5000 step_count assignments;
# a gated second dump additionally waits for 5000 post-arm assignments.
# This is a settled long-lived
# binding, visibly distinct from a fresh per-call one.
if grep -qE '^step_count \| [0-9]+ \| when=[0-9]{4,} \| delta=[^ ]+ \| [a-z]+$' "$ERR1"; then
    pass "sigusr1: module row shape (name|value|when|delta|trajectory) with settled when"
else
    fail "sigusr1: module step_count row missing/misshaped"
fi

# The when=1 counterproof: the live frame's parameter n was bound once this
# call — it must NOT read as settled.
if grep -qE '^# scope=frame$' "$ERR1" \
   && grep -qE '^n \| 2000000000 \| when=1 \| entropy=- \| dH=- \| unobserved$' "$ERR1"; then
    pass "sigusr1: live-frame row with fresh when=1 binding (distinguishable from settled)"
else
    fail "sigusr1: live-frame when=1 row for parameter n missing"
fi

if grep -qE '^loss \| [0-9.]+ \| when=[0-9]{4,} \| delta=[^ ]+ \| [a-z]+$' "$ERR1"; then
    pass "sigusr1: fn-local row carries its accumulated when count"
else
    fail "sigusr1: fn-local loss row missing/misshaped"
fi

# RELEASE the child: every dump this subtest needs has been collected, so let
# the loop wind down (see the header — the child is bounded by this file, not
# by an iteration count that a runtime speedup can outrun).
: > "$SENT1"

# The program must continue correctly after the dump: DONE marker, then a
# clean exit on its own. DONE is a barrier, not proof that teardown exited;
# the owned-child wait is separately bounded.
if poll_file "$OUT1" "^DONE$" 1200; then
    pass "sigusr1: program completed (DONE) after the dump"
else
    fail "sigusr1: program never completed after the dump"
    exit 1
fi
sigusr1_wait "$PID" 100; RC1=$?
if ! sigusr1_running "$PID"; then PIDS="${PIDS% $PID}"; fi
if [ "$RC1" = "0" ]; then
    pass "sigusr1: exit code 0 after the dump"
else
    fail "sigusr1: exit code $RC1 after the dump (expected 0)"
fi

# Sanitizer hygiene on the dump path itself (release build: all absent).
if grep -qE 'AddressSanitizer|LeakSanitizer|runtime error:' "$ERR1"; then
    fail "sigusr1: sanitizer report on stderr (single-thread run)"
else
    pass "sigusr1: no sanitizer report (single-thread run)"
fi

# ---- Subtest 2: dump with a spawned task live --------------------------

cat > "$FIX2" <<'EOF'
step_count is 0
define churn(n) as:
    i is 0
    probe is 0
    loop while i < n:
        i is i + 1
        probe is step_count
        if i % 200000 == 0:
            if file_exists of "@SENT2@":
                return probe
    return probe
t is spawn of [churn, 2500000000]
define train(n) as:
    loss is 5.0
    post_arm_samples is -1
    loop while step_count < n:
        step_count is step_count + 1
        loss is loss * 0.999 + 0.001
        if post_arm_samples < 0:
            if file_exists of "@ARM2@":
                post_arm_samples is 0
        else:
            if post_arm_samples < 5000:
                post_arm_samples is post_arm_samples + 1
                if post_arm_samples == 5000:
                    print of "POST_ARM_READY"
        if step_count == 5000:
            print of "READY"
        if step_count % 200000 == 0:
            if file_exists of "@SENT2@":
                return loss
    return loss
r is train of 2000000000
thread_join of t
print of "DONE"
EOF
sigusr1_replace_sentinel "$FIX2" "@SENT2@" "$SENT2" || exit 1
sigusr1_replace_sentinel "$FIX2" "@ARM2@" "$ARM2" || exit 1
rm -f "$ARM2"

"$EIGS" "$FIX2" > "$OUT2" 2> "$ERR2" &
PID=$!
PIDS="$PIDS $PID"

if poll_file "$OUT2" "^READY$" 600; then
    pass "sigusr1-mt: child reached its loop with a task live"
else
    fail "sigusr1-mt: child never printed READY"
    exit 1
fi

if ! kill -USR1 "$PID" 2>/dev/null; then
    fail "sigusr1-mt: child exited before the signal"
fi

# Whichever thread observes the flag dumps; the module scope is in both
# views, so the settled module row is deterministic.
if poll_file "$ERR2" "^# end dump$" 600; then
    pass "sigusr1-mt: dump arrived under a live task"
else
    fail "sigusr1-mt: no dump on stderr after SIGUSR1"
    exit 1
fi

# Each child owns its observer gate. As in the single-thread control,
# collect a second populated dump after a closed first dump arms this child.
if grep -q "observer gate CLOSED" "$ERR2"; then
    : > "$ARM2"
    if ! poll_file "$OUT2" "^POST_ARM_READY$" 600; then
        fail "sigusr1-mt: child never completed 5000 assignments after the gate armed"
        exit 1
    fi
    DUMPS_BEFORE=$(grep -c '^# end dump$' "$ERR2")
    kill -USR1 "$PID" 2>/dev/null || true
    for _ in $(seq 1 600); do
        [ "$(grep -c '^# end dump$' "$ERR2")" -gt "$DUMPS_BEFORE" ] && break
        sleep 0.1
    done
    if [ "$(grep -c '^# end dump$' "$ERR2")" -le "$DUMPS_BEFORE" ]; then
        fail "sigusr1-mt: no second dump after the gate armed"
        exit 1
    fi
fi

if grep -qE '^step_count \| [0-9]+ \| when=[0-9]{4,} \| delta=[^ ]+ \| [a-z]+$' "$ERR2"; then
    pass "sigusr1-mt: module row shape with settled when"
else
    fail "sigusr1-mt: module step_count row missing/misshaped"
    sed 's/^/    dump: /' "$ERR2"
fi

# RELEASE the worker and the main loop (same rule as subtest 1).
: > "$SENT2"

if poll_file "$OUT2" "^DONE$" 1200; then
    pass "sigusr1-mt: program completed (DONE) after the dump"
else
    fail "sigusr1-mt: program never completed after the dump"
    exit 1
fi
sigusr1_wait "$PID" 100; RC2=$?
if ! sigusr1_running "$PID"; then PIDS="${PIDS% $PID}"; fi

# Share the main runner's rc_ok classification rather than restating it: a
# LeakSanitizer nonzero exit from the known spawn-thread leak shapes counts as
# a pass-with-note; any hard ASan/UBSan report is a failure in both subtests.
#
# #968: the restatement here was `grep -qE 'AddressSanitizer|runtime error:'`,
# which matched the BENIGN "SUMMARY: AddressSanitizer: N byte(s) leaked in M
# allocation(s)." line that ASan's integrated LeakSanitizer prints on a
# leak-only run — so the tolerated case could never be reached and normal
# leak-only output was reported as a hard ASan/UBSan failure. The
# classification now lives in tests/lsan_classify.sh (mutation-proven by
# tests/test_lsan_classify.sh) and is not restated at call sites.
. "$TESTS_DIR/lsan_classify.sh"

lsan_classify "$(cat "$ERR2")"
case $? in
    1)
        fail "sigusr1-mt: ASan/UBSan report on stderr"
        ;;
    0)
        if [ "$RC2" = "0" ]; then
            pass "sigusr1-mt: clean exit after the dump"
        else
            pass "sigusr1-mt: LeakSanitizer nonzero exit (known spawn-thread leak shape; tolerated like rc_ok)"
        fi
        ;;
    *)
        if [ "$RC2" = "0" ]; then
            pass "sigusr1-mt: clean exit after the dump"
        else
            fail "sigusr1-mt: exit code $RC2 after the dump (expected 0)"
        fi
        ;;
esac

exit "$FAILED"
