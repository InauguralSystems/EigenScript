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

# #3109: a container that reaches a thread WITHOUT a binding read. A
# vm_run_bytecode function carries its constant pool to any thread; the
# constant must raise the owner error in both tiers. "heated" and "jit" heat
# the getter into the JIT, and their default-tier rows assert that it
# compiled, so they cannot pass on the interpreter alone. "jit" is the row a
# JIT that embeds the constant's pointer fails (see the fixture's header).
for ac_case in "short:1" "short:0" "heated:1" "heated:0" "jit:1" "jit:0" "rebind:1" "rebind:0"; do
    ac_mode=${ac_case%%:*}; ac_off=${ac_case#*:}
    TOTAL=$((TOTAL + 1))
    if [ "$ac_off" = 1 ]; then
        AC_OUT=$(EIGS_JIT_OFF=1 suite_program_run thread_const_race.eigs $EIGS_TMO ./eigenscript "$TESTS_DIR/thread_const_race.eigs" "$ac_mode" </dev/null 2>&1)
        AC_RC=$?
    else
        AC_OUT=$(EIGS_JIT_STATS=1 suite_program_run thread_const_race.eigs $EIGS_TMO ./eigenscript "$TESTS_DIR/thread_const_race.eigs" "$ac_mode" </dev/null 2>&1)
        AC_RC=$?
    fi
    ac_jit_ok=1
    # Only where the JIT exists (x86-64) and is not switched off for the lane.
    if [ "$ac_mode" != short ] && [ "$ac_off" = 0 ] &&
       [ "$JIT_BACKEND" != jit-backend=none ] && [ -z "${EIGS_JIT_OFF:-}" ] &&
       ! grep -Eq '^\[jit\] scanned=[0-9]+ compiled=[1-9]' <<< "$AC_OUT"; then
        ac_jit_ok=0
    fi
    if rc_expect 1 "$AC_RC" "$AC_OUT" && [ "$ac_jit_ok" = 1 ] &&
       grep -Fq "list belongs to owner thread" <<< "$AC_OUT"; then
        PASS=$((PASS + 1))
        echo "  PASS: foreign constant rejected ($ac_mode, JIT_OFF=$ac_off)"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: foreign constant ($ac_mode, JIT_OFF=$ac_off, rc=$AC_RC, jit=$ac_jit_ok)"
        printf '%s\n' "$AC_OUT" | eigs_failure_output
    fi
done

# #3109: a worker may list a module that exports a container it cannot
# read. keys/len/truthiness take names only; values and field reads raise.
TOTAL=$((TOTAL + 1))
AC_OUT=$(suite_program_run confine_keys.eigs $EIGS_TMO ./eigenscript "$TESTS_DIR/confine_keys_modules/confine_keys.eigs" </dev/null 2>&1)
AC_RC=$?
if rc_ok "$AC_RC" "$AC_OUT" && grep -Fxq 'confine keys: PASS' <<< "$AC_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: worker lists a module exporting a container"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: worker keys of module (rc=$AC_RC)"
    printf '%s\n' "$AC_OUT" | eigs_failure_output
fi
