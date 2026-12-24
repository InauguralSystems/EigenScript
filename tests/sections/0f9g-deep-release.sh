echo "[0f9g] Containers nested to any depth are released in a small C stack"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
DEEPREL_OUT=$(bash "$TESTS_DIR/test_deep_release.sh" 2>&1); DEEPREL_RC=$?
if [ "$DEEPREL_RC" -eq 0 ] && grep -Fxq 'PASS: deep release' <<< "$DEEPREL_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: deep lists, dictionaries and functions are released"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: deep lists, dictionaries and functions are released (rc=$DEEPREL_RC)"
    echo "$DEEPREL_OUT"
fi
