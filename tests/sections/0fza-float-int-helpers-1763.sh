echo "[0fza] Typed float-to-int helper boundaries (#1763)"
TOTAL=$((TOTAL + 1))
# This standalone UBSan binary is built on every lane, including build.sh and
# macOS arm64. It does not link or relink the running runtime variant.
# -B rebuilds the binary on every run, so its compiler warnings are always
# in the output the check below reads (a cached binary would hide them).
FTI_OUTPUT=$({ make -B --no-print-directory -C "$TESTS_DIR/.." build/test/test_float_int &&
    FTI_CC=$(make --no-print-directory -C "$TESTS_DIR/.." print-CC) &&
    CC="$FTI_CC" python3 "$TESTS_DIR/test_float_int_types.py" &&
    $EIGS_TMO "$TESTS_DIR/../build/test/test_float_int"; } 2>&1); FTI_RC=$?
FTI_CLASS=0
lsan_classify "$FTI_OUTPUT" || FTI_CLASS=$?
if [ "$FTI_RC" -eq 0 ] && [ "$FTI_CLASS" -eq 2 ] &&
   ! grep -q 'warning:' <<< "$FTI_OUTPUT" &&
   grep -qx 'float-int-types: checks=52 failures=0' <<< "$FTI_OUTPUT" &&
   grep -qx 'float-int: types=15 checks=176193 failures=0' <<< "$FTI_OUTPUT"; then
    PASS=$((PASS + 1)); echo "  PASS: 15 integer types match the exact frexp oracle with unchanged failure outputs and zero UBSan reports"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: float-to-int boundary binary (rc=$FTI_RC, sanitizer-class=$FTI_CLASS)"
    printf '%s\n' "$FTI_OUTPUT" | eigs_failure_output
fi
echo ""
