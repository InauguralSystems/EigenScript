echo "[99re] Regex errors cannot return a partial result (#3283)"
TOTAL=$((TOTAL + 1))
REGEX_ERR_OUT=$(
    variant=${EIGS_ACTIVE_VARIANT:-release}
    target="build/$variant/test_regex_errors"
    make --no-print-directory -C .. "REGEX_VARIANT=$variant" "$target" 2>&1 || exit 1
    $EIGS_TMO "../$target" "$TESTS_DIR/fixtures/regex_errors/errors.eigs" 2>&1
); REGEX_ERR_RC=$?
if rc_ok "$REGEX_ERR_RC" "$REGEX_ERR_OUT" &&
   grep -qxF 'PASS: 14 regex failures and 3 no-match controls' <<< "$REGEX_ERR_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: regex compilation, matching and partial output failures"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: regex errors (rc=$REGEX_ERR_RC)"
    printf '%s\n' "$REGEX_ERR_OUT" | eigs_failure_output
fi
unset REGEX_ERR_OUT REGEX_ERR_RC
echo ""
