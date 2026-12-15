echo "[42logistic] Logistic-map Lyapunov reference"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/../tools/logistic_oracle.py" >/dev/null; then
    PASS=$((PASS + 1))
    echo "  PASS: 52 periodic, 38 chaotic and 11 ambiguous"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: logistic-map reference"
fi
