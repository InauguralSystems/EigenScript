echo "[42og] Explain the first observer gate decision (#3416)"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_obs_gate_cause.py" "$EIGS"; then
    PASS=$((PASS + 1))
    echo "  PASS: observer reader, load limits and late arming"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: observer gate diagnostics"
fi
