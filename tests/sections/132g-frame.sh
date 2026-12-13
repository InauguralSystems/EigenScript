echo "[132g] Frame capture preserves RGB order and row pitch"
check_binary_fingerprint
FRAME_TMP=$(mktemp -d) || exit 1
FRAME_OUT=$(EIGS_TMO="$EIGS_TMO" bash "$TESTS_DIR/../tools/ui_screenshots.sh" "$FRAME_TMP" --control-only 2>&1)
FRAME_RC=$?
rm -rf "$FRAME_TMP"
if rc_ok "$FRAME_RC" "$FRAME_OUT" && grep -qxF 'Captured control' <<< "$FRAME_OUT"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: exact RGB control"
elif rc_expect 1 "$FRAME_RC" "$FRAME_OUT" && ! gfx_renderer_required && grep -qxF 'SKIP: renderer unavailable' <<< "$FRAME_OUT"; then
    section_skip "renderer unavailable"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: RGB control (rc=$FRAME_RC)"
    printf '%s\n' "$FRAME_OUT" | eigs_failure_output
fi
echo ""
