echo "[0g6] Buffer transport and arithmetic (#2444)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
BUFFER_IEEE_OUT=$(python3 "$TESTS_DIR/nonfinite_buffers.py" "$EIGS" 2>&1); BUFFER_IEEE_RC=$?
printf '%s\n' "$BUFFER_IEEE_OUT"
if rc_ok "$BUFFER_IEEE_RC" "$BUFFER_IEEE_OUT" && [ "$BUFFER_IEEE_RC" -eq 0 ] && grep -q '^PASS: nonfinite buffer contracts' <<< "$BUFFER_IEEE_OUT"; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: nonfinite buffer contracts (rc=$BUFFER_IEEE_RC)"
fi
