#!/usr/bin/env bash
EIGS=${EIGS:?EIGS must point to the EigenScript binary}
WORK=$(mktemp -d) || exit 1
trap 'rm -rf "$WORK"' EXIT
cat >"$WORK/off.eigs" <<'EIG'
total is 1
was is record_history of 0
total is 2
total is 3
print of f"history was {was}"
EIG

cat >"$WORK/prev.eigs" <<'EIG'
total is 1
record_history of 1
total is 2
record_history of 0
total is 3
print of (prev of total)
EIG

cat >"$WORK/observer.eigs" <<'EIG'
x is 1
x is 2
saved is (how is x at 2)
record_history of 0
x is 200
print of [saved != null, saved == (how is x at 2)]
EIG

# #3414: each switch returns the previous setting even with a tape open.
cat >"$WORK/toggle.eigs" <<'EIG'
record_history of 1
total is 1
first_off is record_history of 0
total is total + 1
on_again is record_history of 1
total is total + 1
last_off is record_history of 0
total is total + 1
print of [first_off, on_again, last_off, total]
EIG

cat >"$WORK/locals.eigs" <<'EIG'
define adjust(n) as:
    local subtotal is n
    record_history of 0
    subtotal is subtotal + 2
    return subtotal
print of (adjust of 40)
EIG

# Cross the default JIT on-stack replacement threshold of 5000 back edges.
cat >"$WORK/hot.eigs" <<'EIG'
define count_up(n) as:
    local i is 0
    record_history of 0
    loop while i < n:
        i is i + 1
    return i
print of (count_up of 6000)
EIG

# Join directly so only the worker assigns after disabling history.
cat >"$WORK/worker.eigs" <<'EIG'
define worker(n) as:
    record_history of 0
    local result is n
    result is result + 1
    return result
print of (thread_join of (spawn of [worker, 40]))
EIG

echo "PLAN: 26"
failed=0
observed=$(EIGS_TRACE="$WORK/observer.tape" "$EIGS" "$WORK/observer.eigs" 2>&1); obs_rc=$?
if [ "$obs_rc" -eq 0 ] && [ "$observed" = '[true, true]' ]; then
    echo "PASS: tape-only assignments preserve the last retained observer snapshot"
else
    echo "FAIL: observer snapshot after disabling history (rc=$obs_rc): $observed"
    failed=1
fi
prev_out=$("$EIGS" "$WORK/prev.eigs" 2>&1); prev_rc=$?
if [ "$prev_rc" -eq 0 ] && [ "$prev_out" = 1 ]; then
    echo "PASS: plain prev history after disabling remains unchanged"
else
    echo "FAIL: plain prev history after disabling (rc=$prev_rc): $prev_out"
    failed=1
fi

# Check all three runs against the same answer, then check the tape itself.
check_tape() {
    local program=$1 expected=$2 assignments=$3 sample=$4 cap=${5:-none}
    local tape="$WORK/$program-$cap.tape" label="$program (heap $cap)"
    local mode out rc count
    local -a heap vars
    if [ "$cap" = none ]; then
        heap=()
    else
        heap=("EIGS_MAX_HEAP=$cap")
    fi
    for mode in plain record replay; do
        case $mode in
            plain) vars=("${heap[@]}") ;;
            record) vars=("${heap[@]}" "EIGS_TRACE=$tape") ;;
            replay) vars=("${heap[@]}" "EIGS_REPLAY=$tape" "EIGS_REPLAY_STRICT=1") ;;
        esac
        out=$(env "${vars[@]}" "$EIGS" "$WORK/$program.eigs" 2>&1); rc=$?
        if [ "$rc" -eq 0 ] && [ "$out" = "$expected" ]; then
            echo "PASS: $label $mode prints $expected"
        else
            echo "FAIL: $label $mode (rc=$rc) expected $expected, got $out"
            failed=1
        fi
    done
    if [ -f "$tape" ]; then
        if count=$(awk '/^A / { n++ } END { print n+0 }' "$tape") &&
           [ "$count" -eq "$assignments" ] && grep -Fxq "$sample" "$tape"; then
            echo "PASS: $label tape retains $assignments assignments including $sample"
        else
            echo "FAIL: $label tape has $count assignments, expected $assignments including $sample"
            failed=1
        fi
    else
        echo "FAIL: $label tape was not written"
        failed=1
    fi
}

for cap in none 4194304; do
    check_tape off 'history was 0' 4 'A 0 total=3' "$cap"
done
check_tape toggle '[1, 0, 1, 4]' 7 'A 0 total=4'
# Each define adds one assignment. The loop also sets __loop_exit__.
check_tape locals 42 3 'A 0 subtotal=42'
check_tape hot 6000 6003 'A 0 i=6000'
check_tape worker 41 3 'A 1 result=41'
exit "$failed"
