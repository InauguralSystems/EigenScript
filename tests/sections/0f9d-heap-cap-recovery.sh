echo "[0f9d] Heap cap recovery: caught errors stay caught, released values return capacity"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
HEAPREC_OUT=$(bash "$TESTS_DIR/test_heap_cap_recovery.sh" 2>&1); HEAPREC_RC=$?
if [ "$HEAPREC_RC" -eq 0 ] && grep -Fxq 'PASS: heap cap recovery' <<< "$HEAPREC_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: heap cap recovery"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: heap cap recovery (rc=$HEAPREC_RC)"
    echo "$HEAPREC_OUT"
fi
