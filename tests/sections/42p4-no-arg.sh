echo "[42p4] Zero-argument builtin guards and W025 (#2372)"
TOTAL=$((TOTAL + 1))
no_arg_out=$(python3 "$TESTS_DIR/no_arg.py" "$EIGS" 2>&1)
no_arg_rc=$?
if rc_ok "$no_arg_rc" "$no_arg_out" && [ "$no_arg_rc" -eq 0 ] &&
   grep -q '^PASS: no-arg signatures=' <<< "$no_arg_out"; then
    PASS=$((PASS + 1))
    echo "  $no_arg_out"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: no-argument builtin contract"
    echo "$no_arg_out" | sed 's/^/    /'
fi
