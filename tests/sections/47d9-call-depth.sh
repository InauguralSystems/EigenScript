echo "[47d9] Configurable live-frame limit"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_call_depth.py" ./eigenscript; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi
