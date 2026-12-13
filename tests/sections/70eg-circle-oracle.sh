echo "[70eg] Exact circle classification and high precision points (#2298)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
CIRCLE_OUT=$(python3 "$TESTS_DIR/circle_oracle.py" "$EIGS" 2>&1); CIRCLE_RC=$?
printf '%s\n' "$CIRCLE_OUT"
if rc_ok "$CIRCLE_RC" "$CIRCLE_OUT" && [ "$CIRCLE_RC" -eq 0 ] && grep -q '^PASS:' <<< "$CIRCLE_OUT"; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: circle oracle (rc=$CIRCLE_RC)"
fi
