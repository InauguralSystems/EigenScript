echo "[132d] Filled polygon pixels (#2729)"
check_binary_fingerprint
GP_OUT=$(gfx_headless_run 30 ./eigenscript ../tests/fixtures/gfx_polygon/pixels.eigs </dev/null 2>&1); GP_RC=$?
if rc_ok "$GP_RC" "$GP_OUT"; then GP_CLEAN=1; else GP_CLEAN=0; fi
if [ "$GP_CLEAN" = 1 ] && grep -qxF 'All tests passed.' <<< "$GP_OUT"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: triangle, concave and crossing polygons, clipping and blend modes"
elif [ "$GP_CLEAN" = 1 ] && ! gfx_renderer_required && grep -q '^SKIP:' <<< "$GP_OUT"; then
    section_skip "$(grep '^SKIP:' <<< "$GP_OUT")"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: polygon pixels (rc=$GP_RC)"
    printf '%s\n' "$GP_OUT" | eigs_failure_output
fi
unset GP_OUT GP_RC GP_CLEAN
echo ""
