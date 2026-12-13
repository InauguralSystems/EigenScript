echo "[0g2] eprint writes print's rendering to the open stderr stream (#1636)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
EPRINT_1636_OUT=$(python3 "$TESTS_DIR/test_eprint_1636.py" "$EIGS" 2>&1); EPRINT_1636_RC=$?
if rc_ok "$EPRINT_1636_RC" "$EPRINT_1636_OUT" && [ "$EPRINT_1636_RC" -eq 0 ] &&
   grep -qE '^eprint contract: [0-9]+ passed, 0 failed, [0-9]+ skipped \([0-9]+ declared\)$' <<< "$EPRINT_1636_OUT"; then
    PASS=$((PASS + 1)); echo "  PASS: eprint: separate and merged streams, capture/replay, failed writes, SIGPIPE, whole lines during concurrent parsing"
    grep -E '^(SKIP: |eprint contract: )' <<< "$EPRINT_1636_OUT" | sed 's/^/    /'
else
    FAIL=$((FAIL + 1)); echo "  FAIL: eprint stderr contract (rc=$EPRINT_1636_RC)"
    printf '%s\n' "$EPRINT_1636_OUT" | sed 's/^/      /'
fi
echo ""

TOTAL=$((TOTAL + 1))
if bash "$TESTS_DIR/hosted_stderr.sh" "$EIGS"; then
    PASS=$((PASS + 1)); echo "  PASS: partial stderr writes and replay"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: partial stderr writes and replay"
fi
