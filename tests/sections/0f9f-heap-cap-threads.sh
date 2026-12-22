echo "[0f9f] Heap cap with threads compiling: a source unit raises no other thread (#3182)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
HEAPUNITS_OUT=$(bash "$TESTS_DIR/test_heap_units.sh" 2>&1); HEAPUNITS_RC=$?
if [ "$HEAPUNITS_RC" -eq 0 ] && grep -Eq '^PASS: heap source units \([0-9]+ checks\)$' <<< "$HEAPUNITS_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: heap accounting of source units"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: heap accounting of source units (rc=$HEAPUNITS_RC)"
    echo "$HEAPUNITS_OUT"
fi
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
HEAPTHREADS_OUT=$(bash "$TESTS_DIR/test_heap_cap_threads.sh" 2>&1); HEAPTHREADS_RC=$?
if [ "$HEAPTHREADS_RC" -eq 0 ] && grep -Fxq 'PASS: heap cap with compiling threads' <<< "$HEAPTHREADS_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: heap cap with compiling threads"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: heap cap with compiling threads (rc=$HEAPTHREADS_RC)"
    echo "$HEAPTHREADS_OUT"
fi
