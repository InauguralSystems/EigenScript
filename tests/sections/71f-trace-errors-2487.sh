echo "[71f] Trace recording errors and cut sessions (#2487)"
trace_2487_out=$(python3 "$TESTS_DIR/test_trace_errors_2487.py" "$EIGS" 2>&1); trace_2487_rc=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$trace_2487_out" "$trace_2487_rc" '^PASS:' '^FAIL:' && rc_ok "$trace_2487_rc" "$trace_2487_out"; then
    PASS=$((PASS + 1)); echo "  PASS: trace recording, replay and step"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: trace errors (${CHILD_PLAN_ERROR:-rc=$trace_2487_rc})"
fi
printf '%s\n' "$trace_2487_out" | sed 's/^/  /'
echo ""
