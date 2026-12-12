echo "[0g4] Per-thread parse diagnostics (#2693)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
DIAG2693_OUT=$(python3 "$TESTS_DIR/test_parse_diagnostics_2693.py" "$EIGS" 2>&1); DIAG2693_RC=$?
if rc_ok "$DIAG2693_RC" "$DIAG2693_OUT" && [ "$DIAG2693_RC" -eq 0 ] &&
   grep -qxF 'PASS: parse diagnostics stay local and worker reports reach stderr' <<< "$DIAG2693_OUT"; then
    PASS=$((PASS + 1)); echo "  $DIAG2693_OUT"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: per-thread parse diagnostics (rc=$DIAG2693_RC)"
    printf '%s\n' "$DIAG2693_OUT" | sed 's/^/      /'
fi
echo ""
