echo "[70g2] Generator sanitizer diagnostics and worker budgets (#2610, #3457)"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_generator_classifier.py"; then
    PASS=$((PASS + 1)); echo "  PASS: generator sanitizer diagnostics and worker budgets"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: generator sanitizer diagnostics or worker budgets"
fi
