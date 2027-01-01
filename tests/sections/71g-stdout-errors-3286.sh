echo "[71g] Standard output failures (#3286)"
check_binary_fingerprint
stdout_3286_out=$(python3 "$TESTS_DIR/test_stdout_errors_3286.py" "$EIGS" 2>&1); stdout_3286_rc=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$stdout_3286_out" "$stdout_3286_rc" '^PASS:' '^FAIL:' && rc_ok "$stdout_3286_rc" "$stdout_3286_out"; then
    PASS=$((PASS + 1)); echo "  PASS: stdout failures and exit status"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: stdout failures and exit status (${CHILD_PLAN_ERROR:-rc=$stdout_3286_rc})"
fi
printf '%s\n' "$stdout_3286_out" | sed 's/^/  /'
echo ""
