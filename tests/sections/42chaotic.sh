echo "[42chaotic] Logistic-map observer sweep"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_logistic.py" "$EIGS"; then
    PASS=$((PASS + 1))
    echo "  PASS: fixed points, periodic windows and chaos"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: logistic-map observer sweep"
fi
