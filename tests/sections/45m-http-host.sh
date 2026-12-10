echo "[45m] HTTP Host validation before routes, auth and static files (#2386)"
HOST_PROBE=$(mktemp "${TMPDIR:-/tmp}/eigs_host_probe_XXXXXX.eigs")
printf 'try:\n    http_route of ["GET", "/probe", "ok"]\ncatch e:\n    print of e.message\n' > "$HOST_PROBE"
HOST_OUT=$(./eigenscript "$HOST_PROBE" 2>&1); HOST_RC=$?
rm -f "$HOST_PROBE"
if ! rc_ok "$HOST_RC" "$HOST_OUT"; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: Host validation capability probe (rc=$HOST_RC)"
    printf '%s\n' "$HOST_OUT"
elif grep -Eq 'undefined variable|capability unavailable' <<< "$HOST_OUT"; then
    section_skip "binary built without HTTP"
else
    TOTAL=$((TOTAL + 1))
    HOST_TEST=$(python3 "$TESTS_DIR/test_http_host.py" "$PWD/eigenscript" 2>&1); HOST_TEST_RC=$?
    if rc_ok "$HOST_TEST_RC" "$HOST_TEST" && grep -qxF 'HTTP_HOST: 6 passed, 0 failed' <<< "$HOST_TEST"; then
        PASS=$((PASS + 1))
        echo "  PASS: HTTP Host contract"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: HTTP Host contract (rc=$HOST_TEST_RC)"
    fi
    printf '%s\n' "$HOST_TEST" | sed 's/^  PASS:/    row ok:/; s/^  FAIL:/    row FAIL:/'
fi
unset HOST_PROBE HOST_OUT HOST_RC HOST_TEST HOST_TEST_RC
echo ""
