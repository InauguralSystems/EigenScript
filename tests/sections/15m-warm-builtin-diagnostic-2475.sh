echo "[15m] Source excerpt and caret for a builtin in a warm callee (#2475)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
warm_builtin_out=$(EIGS="$EIGS" python3 "$TESTS_DIR/test_warm_builtin_diagnostic.py" 2>&1)
warm_builtin_rc=$?
if rc_ok "$warm_builtin_rc" "$warm_builtin_out" &&
   grep -q '^Ran 1 test in ' <<< "$warm_builtin_out" && grep -qx 'OK' <<< "$warm_builtin_out"; then
    PASS=$((PASS + 1)); echo "  PASS: warm builtin error location in all four tiers"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: warm builtin error location (rc=$warm_builtin_rc)"
    printf '%s\n' "$warm_builtin_out"
fi
unset warm_builtin_out warm_builtin_rc
