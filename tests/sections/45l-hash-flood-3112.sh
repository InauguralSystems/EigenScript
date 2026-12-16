echo "[45l] Colliding keys stay fast in every keyed table (#3112, #3143)"
HFL_OUTPUT=$(CHILD_TALLY=HASH_FLOOD bash "$TESTS_DIR/test_hash_flood.sh" 2>&1); HFL_RC=$?
child_counts HFL "$HFL_OUTPUT"
TOTAL=$((TOTAL + HFL_PASS + HFL_FAIL))
PASS=$((PASS + HFL_PASS))
FAIL=$((FAIL + HFL_FAIL))
if [ "$HFL_RC" -ne 0 ] || [ "$HFL_FAIL" -gt 0 ] || [ "$HFL_PASS" -lt 11 ]; then
    if [ "$HFL_FAIL" -eq 0 ]; then TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1)); fi
    echo "  FAIL: hash flood (rc=$HFL_RC pass=$HFL_PASS fail=$HFL_FAIL)"
fi
printf '%s\n' "$HFL_OUTPUT"
echo ""
