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

echo "PLAN: 10"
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
for cap in none 4194304; do
    if [ "$cap" = none ]; then
        heap=()
    else
        heap=("EIGS_MAX_HEAP=$cap")
    fi
    for mode in plain record replay; do
        case $mode in
            plain) vars=("${heap[@]}") ;;
            record) vars=("${heap[@]}" "EIGS_TRACE=$WORK/$cap.tape") ;;
            replay) vars=("${heap[@]}" "EIGS_REPLAY=$WORK/$cap.tape" "EIGS_REPLAY_STRICT=1") ;;
        esac
        out=$(env "${vars[@]}" "$EIGS" "$WORK/off.eigs" 2>&1); rc=$?
        if [ "$rc" -eq 0 ] && [ "$out" = 'history was 0' ]; then
            echo "PASS: $cap $mode returns the same prior history setting"
        else
            echo "FAIL: $cap $mode (rc=$rc): $out"
            failed=1
        fi
    done
    if [ -f "$WORK/$cap.tape" ]; then
        count=$(awk '/^A / { n++ } END { print n+0 }' "$WORK/$cap.tape")
        if [ "$count" -eq 4 ] && grep -Fxq 'A 0 total=3' "$WORK/$cap.tape"; then
            echo "PASS: $cap tape retains all four assignments"
        else
            echo "FAIL: $cap tape has $count assignment records"
            failed=1
        fi
    else
        echo "FAIL: $cap tape was not written"
        failed=1
    fi
done
exit "$failed"
