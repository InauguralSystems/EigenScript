echo "[0f9c] Live heap and sandbox growth budgets"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
HEAP_OUT=$(bash "$TESTS_DIR/test_heap_budget.sh" 2>&1); HEAP_RC=$?
if [ "$HEAP_RC" -eq 0 ] && grep -Fxq 'PASS: heap budget' <<< "$HEAP_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: heap budget"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: heap budget (rc=$HEAP_RC)"
    echo "$HEAP_OUT"
fi
