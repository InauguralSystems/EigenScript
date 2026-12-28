echo "[36a] Failed imports do not publish partial modules (#3254)"
IM3254_OUT=$(EIGS="$EIGS" bash "$TESTS_DIR/test_import_retry_heap_3254.sh" 2>&1); IM3254_RC=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$IM3254_OUT" "$IM3254_RC" '^PASS:' '^FAIL:'; then
    PASS=$((PASS + 1)); echo "  PASS: heap-limited import retries after memory is released"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: heap-limited import retry: $CHILD_PLAN_ERROR"
fi
printf '%s\n' "$IM3254_OUT" | sed 's/^/  /'
unset IM3254_OUT IM3254_RC
