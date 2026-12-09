# An uncaught error inside `unobserved:` must not leave a REPL session (or any
# state that runs again) unobserved: the next line's predicate answered
# "the observer is off" forever (fuzz invariant harness, 2026-10-12).
echo "[0fj] Uncaught error inside unobserved: restores observer depth"
# The REPL reports the uncaught error and carries on, so the session exits 0;
# its status is read too (#2322), or a sanitizer report after the answer passes.
UNOBS_OUT=$(printf 'unobserved:\n    throw of "boom"\n\nx is 1\nx is 2\nprint of (converged of x)\n' | $EIGS_TMO ./eigenscript 2>&1); UNOBS_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$UNOBS_RC" "$UNOBS_OUT" &&
   printf '%s\n' "$UNOBS_OUT" | grep -q 'boom' &&
   ! printf '%s\n' "$UNOBS_OUT" | grep -q 'observer is off' &&
   printf '%s\n' "$UNOBS_OUT" | grep -qE '(^|> )(true|false)$'; then
    PASS=$((PASS + 1)); echo "  PASS: a predicate after an uncaught error in unobserved: is answered"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: observer stayed off after an uncaught error in unobserved:, or the session did not exit clean (rc=$UNOBS_RC: $(printf '%s' "$UNOBS_OUT" | tr '\n' ' ' | cut -c1-200))"
fi
echo ""
