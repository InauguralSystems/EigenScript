echo "[42rec] Checked integer recurrence plans"
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_recurrence.py" "$EIGS"; then
    PASS=$((PASS + 1))
    echo "  PASS: equivalent recurrences and guarded fallback"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: recurrence differential"
fi
