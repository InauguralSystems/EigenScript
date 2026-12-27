echo "[70er] Observer table growth and reader lifetime (#3242)"
check_binary_fingerprint
if [ "${EIGS_ACTIVE_VARIANT_RC:-unset}" = 1 ]; then
    section_skip "direct build has no reusable Make variant objects"
else
    TOTAL=$((TOTAL + 1))
    if [ -z "${EIGS_ACTIVE_VARIANT:-}" ]; then
        FAIL=$((FAIL + 1)); echo "  FAIL: suite binary variant is missing or ambiguous"
    elif ! make -s -C .. EMBED_OBSERVER_VARIANT="$EIGS_ACTIVE_VARIANT" observer-growth-test; then
        FAIL=$((FAIL + 1)); echo "  FAIL: building observer growth test for $EIGS_ACTIVE_VARIANT"
    else
        OBS_GROW_OUT=$($EIGS_TMO "../build/$EIGS_ACTIVE_VARIANT/test_observer_growth" 2>&1); OBS_GROW_RC=$?
        if [ "$OBS_GROW_RC" -eq 0 ] && [ "$(lsan_classify_name "$OBS_GROW_OUT")" = none ] &&
           grep -qxF 'PASS: observer growth' <<< "$OBS_GROW_OUT"; then
            PASS=$((PASS + 1)); echo "  PASS: dense and sparse observer growth, retired reader and heap refusal"
        else
            FAIL=$((FAIL + 1)); echo "  FAIL: observer growth (rc=$OBS_GROW_RC)"
            printf '%s\n' "$OBS_GROW_OUT" | eigs_failure_output
        fi
        unset OBS_GROW_OUT OBS_GROW_RC
    fi
fi
echo ""
