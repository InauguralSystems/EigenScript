echo "[0g5] Exact numeric conversions, matrix products and gradients (#2484, #1416, #2947)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
EXACT_OUT=$(python3 "$TESTS_DIR/exact_numeric.py" "$EIGS" 2>&1); EXACT_RC=$?
printf '%s\n' "$EXACT_OUT"
if rc_ok "$EXACT_RC" "$EXACT_OUT" && [ "$EXACT_RC" -eq 0 ] && [ "$(grep -c '^PASS:' <<< "$EXACT_OUT")" -eq 2 ]; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: exact numeric checks (rc=$EXACT_RC)"
fi
