echo "[42p] Strict byte-list conversion (#1590)"
SB_OUTPUT=$(CHILD_TALLY=STRICT_BYTE_CONVERSION bash "$TESTS_DIR/test_strict_byte_conversion.sh" 2>&1); SB_RC=$?
child_counts SB "$SB_OUTPUT"
TOTAL=$((TOTAL + SB_PASS + SB_FAIL))
PASS=$((PASS + SB_PASS))
FAIL=$((FAIL + SB_FAIL))
printf '%s\n' "$SB_OUTPUT"
if ! rc_ok "$SB_RC" "$SB_OUTPUT" || ! child_plan_ok "$SB_OUTPUT" "$SB_RC" "^(  )?PASS:" "^(  )?FAIL:"; then
    if [ "$SB_FAIL" -eq 0 ]; then
        FAIL=$((FAIL + 1))
        TOTAL=$((TOTAL + 1))
    fi
    echo "  FAIL: strict byte-list conversion summary (rc=$SB_RC)"
fi
echo ""
