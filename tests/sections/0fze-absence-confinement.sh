echo "[0fze] Absence and thread confinement"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
AC_OUT=$(suite_program_run test_absence_confinement.eigs $EIGS_TMO ./eigenscript "$TESTS_DIR/test_absence_confinement.eigs" </dev/null 2>&1)
AC_RC=$?
if rc_ok "$AC_RC" "$AC_OUT" && grep -Fxq 'absence and confinement: PASS' <<< "$AC_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: delivery flags, deadlock, ownership and transfer"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: absence and confinement (rc=$AC_RC)"
    printf '%s\n' "$AC_OUT" | eigs_failure_output
fi

for ac_kind in list dict buffer text_builder; do
    TOTAL=$((TOTAL + 1))
    AC_OUT=$(suite_program_run thread_shared_race.eigs $EIGS_TMO ./eigenscript "$TESTS_DIR/thread_shared_race.eigs" "$ac_kind" </dev/null 2>&1)
    AC_RC=$?
    if [ "$AC_RC" -eq 1 ] && grep -Fq "$ac_kind belongs to owner thread" <<< "$AC_OUT" &&
       [ "$(lsan_classify_name "$AC_OUT")" = none ]; then
        PASS=$((PASS + 1))
        echo "  PASS: foreign $ac_kind access rejected"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: foreign $ac_kind access (rc=$AC_RC)"
        printf '%s\n' "$AC_OUT" | eigs_failure_output
    fi
done
