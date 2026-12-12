echo "[71e] Store writes preserve acknowledged keys and bundle extraction checks close (#2487)"
store_2487_out=$(python3 "$TESTS_DIR/test_store_errors_2487.py" "$EIGS" 2>&1); store_2487_rc=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$store_2487_out" "$store_2487_rc" '^PASS:' '^FAIL:' && rc_ok "$store_2487_rc" "$store_2487_out"; then
    PASS=$((PASS + 1)); echo "  PASS: store I/O failures in three tiers and bundle close"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: store and bundle I/O failures (${CHILD_PLAN_ERROR:-rc=$store_2487_rc})"
fi
printf '%s\n' "$store_2487_out" | sed 's/^/  /'
echo ""
