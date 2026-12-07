echo "[0fzc] Round-and-clamp site migration matches the base (#1763)"
TOTAL=$((TOTAL + 1))
FTI_ROUND_OUTPUT=$(python3 "$TESTS_DIR/test_float_int_round.py" 2>&1); FTI_ROUND_RC=$?
FTI_ROUND_CLASS=0
lsan_classify "$FTI_ROUND_OUTPUT" || FTI_ROUND_CLASS=$?
if [ "$FTI_ROUND_RC" -eq 0 ] && [ "$FTI_ROUND_CLASS" -eq 2 ] &&
   grep -qx 'float-int-round: PASS' <<< "$FTI_ROUND_OUTPUT"; then
    PASS=$((PASS + 1)); echo "  PASS: measured base table for all 23 conversion sites"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: round site differential (rc=$FTI_ROUND_RC, sanitizer-class=$FTI_ROUND_CLASS)"
    printf '%s\n' "$FTI_ROUND_OUTPUT" | eigs_failure_output
fi
unset FTI_ROUND_OUTPUT FTI_ROUND_RC FTI_ROUND_CLASS
echo ""
