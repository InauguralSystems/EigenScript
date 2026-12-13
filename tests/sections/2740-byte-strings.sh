echo "[2740] Byte strings across builtins, output and tape replay"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
BYTE_OUT=$(python3 "$TESTS_DIR/test_byte_strings.py" "$EIGS" 2>&1); BYTE_RC=$?
if [ "$BYTE_RC" -eq 0 ] && grep -q '^BYTE STRINGS OK' <<< "$BYTE_OUT"; then
    PASS=$((PASS + 1)); echo "  PASS: $BYTE_OUT"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: byte strings (rc=$BYTE_RC) $BYTE_OUT"
fi
echo ""
