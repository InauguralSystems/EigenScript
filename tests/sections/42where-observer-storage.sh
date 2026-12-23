echo "[42where] Observer storage for numeric where-only bindings (#3248)"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
if python3 "$TESTS_DIR/test_observer_where_only.py" "$EIGS"; then
    PASS=$((PASS + 1))
    echo "  PASS: where-only storage, history readers and replay"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: where-only storage, history readers and replay"
fi
