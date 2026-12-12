echo "[0fzd] Checked truncation at runtime boundaries (#1763)"
TOTAL=$((TOTAL + 1))
# As in [45o], link only the functions under test and their dependencies.
FTI_TRUNC_OUT=$(
    work=$(mktemp -d "${TMPDIR:-/tmp}/eigs_trunc.XXXXXX") || exit 1
    trap 'rm -f "$work/test"; rmdir "$work"' EXIT
    strip_unused=-Wl,--gc-sections
    if [ "$(uname -s)" = Darwin ]; then strip_unused=-Wl,-dead_strip; fi
    ${CC:-cc} $WERROR_FLAGS -I. -DEIGENSCRIPT_EXT_HTTP=1 -DEIGENSCRIPT_EXT_GFX=1 \
        -ffunction-sections -fdata-sections "$strip_unused" \
        "$TESTS_DIR/test_float_int_trunc.c" float_int.c -lm -o "$work/test" 2>&1 || exit 1
    $EIGS_TMO "$work/test" 2>&1
); FTI_TRUNC_RC=$?
if rc_ok "$FTI_TRUNC_RC" "$FTI_TRUNC_OUT" &&
   grep -qxF 'PASS: checked truncation at runtime boundaries' <<< "$FTI_TRUNC_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: mixed comparisons, iterator indices, timeouts, framebuffer ties and audio rate"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: checked truncation (rc=$FTI_TRUNC_RC)"
    printf '%s\n' "$FTI_TRUNC_OUT" | eigs_failure_output
fi
unset FTI_TRUNC_OUT FTI_TRUNC_RC
echo ""
