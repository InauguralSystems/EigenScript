# sandbox_run is a C-level error boundary: failures belong exclusively in its
# structured return value and must not emit an uncaught diagnostic (#1426,
# #2613). The child covers rt_error, plain throw, throw after a caught error,
# and the first-diagnostic latch shared by rt_error and builtin_throw (#2614).
echo "[108a] sandbox_run Error Containment (#1426, #2613, #2614)"
check_binary_fingerprint
suite_capture_diagnostic sandbox-2613 $EIGS_TMO ./eigenscript ../tests/test_sandbox_error_silence.eigs || exit 1
SB2613_OUT=$SUITE_DIAGNOSTIC_OUT; SB2613_RC=$SUITE_DIAGNOSTIC_RC
SB2613_ERR=$SUITE_DIAGNOSTIC_ERR
TOTAL=$((TOTAL + 1))
if [ "$SB2613_RC" -eq 0 ] && echo "$SB2613_OUT" | grep -q "All tests passed" && [ -z "$SB2613_ERR" ]; then
    PASS=$((PASS + 1)); echo "  PASS: structured sandbox errors returned with empty stderr; first C-call refusal retained"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: sandbox error containment (rc=$SB2613_RC, stderr_bytes=$(printf %s "$SB2613_ERR" | wc -c | tr -d ' '))"
    [ -n "$SB2613_OUT" ] && echo "$SB2613_OUT"
    [ -n "$SB2613_ERR" ] && echo "$SB2613_ERR"
fi

# The sandbox exception must not alter the established host diagnostic.
suite_capture_diagnostic throw-host-2613 $EIGS_TMO ./eigenscript ../tests/test_uncaught_throw_2613.eigs
THROW2613_RC=$SUITE_DIAGNOSTIC_RC; THROW2613_ERR=$SUITE_DIAGNOSTIC_ERR
THROW2613_EXPECTED='mine
     1 | throw of "mine"
       |       ^
  at <module> (../tests/test_uncaught_throw_2613.eigs:1)'
TOTAL=$((TOTAL + 1))
if [ "$THROW2613_RC" -eq 1 ] && [ "$THROW2613_ERR" = "$THROW2613_EXPECTED" ]; then
    PASS=$((PASS + 1)); echo "  PASS: host uncaught throw diagnostic remains byte-exact"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: host uncaught throw diagnostic changed (rc=$THROW2613_RC, stderr_bytes=$(printf %s "$THROW2613_ERR" | wc -c | tr -d ' '))"
    [ -n "$THROW2613_ERR" ] && echo "$THROW2613_ERR"
fi
