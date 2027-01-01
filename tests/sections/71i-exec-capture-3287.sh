echo "[71i] Subprocess output limits and test-runner recovery (#3287)"
check_binary_fingerprint
capture_3287_out=$(python3 "$TESTS_DIR/test_exec_capture_3287.py" "$EIGS" 2>&1); capture_3287_rc=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$capture_3287_out" "$capture_3287_rc" '^PASS:' '^FAIL:' && rc_ok "$capture_3287_rc" "$capture_3287_out"; then
    PASS=$((PASS + 1)); echo "  PASS: output limits, deadlines, child lifetime and --test"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: output limits, deadlines, child lifetime and --test (rc=$capture_3287_rc)"
fi
printf '%s\n' "$capture_3287_out" | sed 's/^/  /'
echo ""
