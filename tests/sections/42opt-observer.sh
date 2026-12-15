echo "[42opt] Observation follows questions about bindings"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_observer_demand.py" "$EIGS"; then
    PASS=$((PASS + 1))
    echo "  PASS: selective observation, bare alias and tape"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: observer demand"
fi
