echo "[2737] Generated syntax boundaries"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_syntax_limits.py" ./eigenscript; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi
