echo "[36b] Recording history off keeps tape assignments and replay parity (#3257)"
TH3257_OUT=$(EIGS="$EIGS" bash "$TESTS_DIR/test_record_history_tape_3257.sh" 2>&1); TH3257_RC=$?
TOTAL=$((TOTAL + 1))
if child_plan_ok "$TH3257_OUT" "$TH3257_RC" '^PASS:' '^FAIL:'; then
    PASS=$((PASS + 1)); echo "  PASS: history setting and assignment records agree across recording and replay"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: history tape and replay parity: $CHILD_PLAN_ERROR"
fi
printf '%s\n' "$TH3257_OUT" | sed 's/^/  /'
unset TH3257_OUT TH3257_RC
