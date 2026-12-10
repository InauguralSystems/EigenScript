echo "[45f2] HTTP route path registration (#2819)"
RP_PROBE=$(mktemp /tmp/eigs_route_path_probe_XXXXXX.eigs)
printf 'print of (http_route of ["GET", "/probe", "ok"])\n' > "$RP_PROBE"
RP_OUT=$(./eigenscript "$RP_PROBE" 2>&1); RP_RC=$?
rm -f "$RP_PROBE"
if grep -Eq 'undefined variable|capability unavailable' <<< "$RP_OUT"; then
    section_skip "binary built without HTTP"
else
    TOTAL=$((TOTAL + 1))
    RP_TEST=$(python3 "$TESTS_DIR/test_http_route_paths.py" 2>&1); RP_TEST_RC=$?
    if rc_ok "$RP_RC" "$RP_OUT" && rc_ok "$RP_TEST_RC" "$RP_TEST" &&
       grep -qxF 'ROUTE_PATHS: 52 passed, 0 failed' <<< "$RP_TEST"; then
        PASS=$((PASS + 1))
        echo "  PASS: HTTP route path contract"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: HTTP route path contract (probe=$RP_RC rows=$RP_TEST_RC)"
        printf '%s\n' "$RP_OUT"
    fi
    printf '%s\n' "$RP_TEST"
fi
unset RP_PROBE RP_OUT RP_RC RP_TEST RP_TEST_RC
echo ""
