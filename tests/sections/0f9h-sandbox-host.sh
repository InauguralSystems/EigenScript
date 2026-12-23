echo "[0f9h] What a sandbox run shares with its host"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
SBHOST_OUT=$(bash "$TESTS_DIR/test_sandbox_host.sh" 2>&1); SBHOST_RC=$?
if [ "$SBHOST_RC" -eq 0 ] && grep -Fxq 'sandbox host: 36 checks, 0 failed' <<< "$SBHOST_OUT" &&
   grep -Eq '^PASS: text that names a file does not read it \(peak=[0-9]+\)$' <<< "$SBHOST_OUT" &&
   grep -Eq '^PASS: a finished run is small until a collection \(peak=[0-9]+\)$' <<< "$SBHOST_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: host functions, modules and files that sandboxed code names"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: host functions, modules and files that sandboxed code names (rc=$SBHOST_RC)"
    echo "$SBHOST_OUT"
fi
