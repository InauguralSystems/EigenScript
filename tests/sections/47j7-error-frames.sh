echo "[47j7] Preserved frames and explicit causes"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_error_frames.py" ./eigenscript; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi
