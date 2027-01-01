echo "[71h] File and stdin read errors survive replay (#3285)"
check_binary_fingerprint
read_3285_out=$(python3 "$TESTS_DIR/test_read_errors_3285.py" "$EIGS" 2>&1); read_3285_rc=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$read_3285_out" "$read_3285_rc" '^PASS:' '^FAIL:' && rc_ok "$read_3285_rc" "$read_3285_out"; then
    PASS=$((PASS + 1)); echo "  PASS: read failures, short files, EOF and replay"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: read failures, short files, EOF and replay (rc=$read_3285_rc)"
fi
printf '%s\n' "$read_3285_out" | sed 's/^/  /'
echo ""
