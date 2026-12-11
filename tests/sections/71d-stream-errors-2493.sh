echo "[71d] Stream writers report the first I/O failure (#2493)"
stream_2493_out=$(python3 "$TESTS_DIR/test_stream_errors_2493.py" "$EIGS" 2>&1); stream_2493_rc=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$stream_2493_out" "$stream_2493_rc" '^PASS:' '^FAIL:' && rc_ok "$stream_2493_rc" "$stream_2493_out"; then
    PASS=$((PASS + 1)); echo "  PASS: stream failures and teardown in all three tiers"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: stream failures and teardown (${CHILD_PLAN_ERROR:-rc=$stream_2493_rc})"
fi
printf '%s\n' "$stream_2493_out" | sed 's/^/  /'
echo ""
