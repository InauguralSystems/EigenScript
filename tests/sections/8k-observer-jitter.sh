echo "[8k] Observer jitter at the decay and growth boundary"
# Direct build.sh builds have no variant objects to reuse.
JITTER_VARIANT=$("$TESTS_DIR/../tools/active_variant.sh" "$TESTS_DIR/..") || JITTER_VARIANT=release
JITTER_OUTPUT=$({ make --no-print-directory -C "$TESTS_DIR/.." -f tests/observer_jitter.mk \
    JITTER_VARIANT="$JITTER_VARIANT" observer-jitter &&
    $EIGS_TMO "$TESTS_DIR/../build/$JITTER_VARIANT/test_observer_jitter"; } 2>&1); JITTER_RC=$?
printf '%s\n' "$JITTER_OUTPUT"
check_program_status "seeded numeric observer windows" "$JITTER_RC" "$JITTER_OUTPUT" "observer jitter failures=0"
echo ""
