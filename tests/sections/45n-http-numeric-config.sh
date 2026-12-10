# #2389/#2761: whole numeric configuration values, refusals before bind,
# per-caller shared-store errors and environment-independent fetch replay.
echo "[45n] HTTP numeric configuration"
NUMERIC_PROBE=$(mktemp "${TMPDIR:-/tmp}/eigs_numeric_probe_XXXXXX.eigs")
printf 'try:\n    http_route of ["GET", "/probe", "ok"]\ncatch e:\n    print of e.message\n' > "$NUMERIC_PROBE"
NUMERIC_OUT=$(./eigenscript "$NUMERIC_PROBE" 2>&1); NUMERIC_RC=$?
rm -f "$NUMERIC_PROBE"
if ! rc_ok "$NUMERIC_RC" "$NUMERIC_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: HTTP numeric configuration probe (rc=$NUMERIC_RC)"
    printf '%s\n' "$NUMERIC_OUT"
elif grep -Eq 'undefined variable|capability unavailable' <<< "$NUMERIC_OUT"; then
    section_skip "binary built without HTTP"
else
    NUMERIC_TEST=$(python3 "$TESTS_DIR/test_http_numeric_config.py" 2>&1); NUMERIC_TEST_RC=$?
    TOTAL=$((TOTAL + 1))
    if rc_ok "$NUMERIC_TEST_RC" "$NUMERIC_TEST" &&
       grep -qxF 'HTTP_NUMERIC_CONFIG: 200 passed, 0 failed, 200 checked' <<< "$NUMERIC_TEST"; then
        PASS=$((PASS + 1))
        echo "  PASS: HTTP numeric configuration contract (200 checks)"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: HTTP numeric configuration contract (rc=$NUMERIC_TEST_RC)"
        printf '%s\n' "$NUMERIC_TEST"
    fi
fi
unset NUMERIC_PROBE NUMERIC_OUT NUMERIC_RC NUMERIC_TEST NUMERIC_TEST_RC
echo ""
