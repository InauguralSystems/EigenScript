echo "[70g2] Generator sanitizer classifier failures (#2610)"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_generator_classifier.py"; then
    PASS=$((PASS + 1)); echo "  PASS: generators reject a broken sanitizer classifier"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: generator sanitizer classifier checks"
fi
