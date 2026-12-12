echo "[96c] Package version and capability requirements (#2175, #1159)"
TOTAL=$((TOTAL + 1))
PRQ_OUT=$(python3 "$TESTS_DIR/test_pkg_requires.py" ./eigenscript 2>&1); PRQ_RC=$?
if rc_ok "$PRQ_RC" "$PRQ_OUT" && grep -qxF 'PKG_REQUIRES: 10 passed, 0 failed, 15 CLI checks' <<< "$PRQ_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: package requirements at install, verify and import"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: package requirements (rc=$PRQ_RC)"
    printf '%s\n' "$PRQ_OUT"
fi
unset PRQ_OUT PRQ_RC
echo ""
