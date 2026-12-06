echo "[0fzb] Exact float-to-int site migration matches the base (#1763)"
TOTAL=$((TOTAL + 1))
FTI_EXACT_OUTPUT=$(python3 "$TESTS_DIR/test_float_int_exact.py" "$EIGS" 2>&1); FTI_EXACT_RC=$?
FTI_EXACT_CLASS=0
lsan_classify "$FTI_EXACT_OUTPUT" || FTI_EXACT_CLASS=$?
if [ "$FTI_EXACT_RC" -eq 0 ] && [ "$FTI_EXACT_CLASS" -eq 2 ] &&
   grep -qx 'float-int-exact: PASS' <<< "$FTI_EXACT_OUTPUT"; then
    PASS=$((PASS + 1)); echo "  PASS: base formatting bytes and fused local-index bytecode"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: exact site differential (rc=$FTI_EXACT_RC, sanitizer-class=$FTI_EXACT_CLASS)"
    printf '%s\n' "$FTI_EXACT_OUTPUT" | eigs_failure_output
fi
unset FTI_EXACT_OUTPUT FTI_EXACT_RC FTI_EXACT_CLASS
echo ""
