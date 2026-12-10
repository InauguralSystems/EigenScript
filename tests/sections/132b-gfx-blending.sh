echo "[132b] Graphics blend modes and line/point alpha (#2727, #2728)"
check_binary_fingerprint
GB_OUT=$(suite_program_run test_gfx_blending.eigs gfx_headless_run 30 ./eigenscript ../tests/test_gfx_blending.eigs </dev/null 2>&1); GB_RC=$?
if rc_ok "$GB_RC" "$GB_OUT"; then GB_CLEAN=1; else GB_CLEAN=0; fi
if [ "$GB_CLEAN" = 1 ] && grep -qxF 'All tests passed.' <<< "$GB_OUT"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: blend modes and alpha verified through pixel readback"
elif [ "$GB_CLEAN" = 1 ] && ! gfx_renderer_required && grep -q '^SKIP:' <<< "$GB_OUT"; then
    section_skip "$(grep '^SKIP:' <<< "$GB_OUT")"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: graphics blend and alpha pixels (rc=$GB_RC)"
    printf '%s\n' "$GB_OUT" | eigs_failure_output
fi
echo ""
