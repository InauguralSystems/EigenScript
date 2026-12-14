echo "[132g] Frame capture preserves RGB order and row pitch"
check_binary_fingerprint
FRAME_TMP=$(mktemp -d) || exit 1
FRAME_OUT=$(EIGS_TMO="$EIGS_TMO" bash "$TESTS_DIR/../tools/ui_screenshots.sh" "$FRAME_TMP" --control-only 2>&1)
FRAME_RC=$?
if rc_ok "$FRAME_RC" "$FRAME_OUT" && grep -qxF 'Captured control' <<< "$FRAME_OUT"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: exact RGB control"

    # Both presents must be side-effect free in each tape mode. Checking
    # the directory also catches a writer that silently ignores EEXIST.
    FRAME_PROG="$TESTS_DIR/fixtures/ui_screenshots/tape.eigs"
    FRAME_REC=$(gfx_headless_run 30 env EIGS_GFX_DUMP="$FRAME_TMP" ./eigenscript --trace "$FRAME_TMP/tape" "$FRAME_PROG" 2>&1)
    FRAME_REC_RC=$?
    FRAME_PLAY=$(gfx_headless_run 30 env EIGS_GFX_DUMP="$FRAME_TMP" EIGS_REPLAY="$FRAME_TMP/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$FRAME_PROG" 2>&1)
    FRAME_PLAY_RC=$?
    TOTAL=$((TOTAL + 1))
    if rc_ok "$FRAME_REC_RC" "$FRAME_REC" && rc_ok "$FRAME_PLAY_RC" "$FRAME_PLAY" &&
       [ -s "$FRAME_TMP/tape" ] && [ ! -e "$FRAME_TMP/frame.ppm" ] &&
       [ "$FRAME_REC" = "Presented twice" ] && [ "$FRAME_PLAY" = "$FRAME_REC" ]; then
        PASS=$((PASS + 1))
        echo "  PASS: record and strict replay skip frame capture"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: capture during record ($FRAME_REC_RC) or replay ($FRAME_PLAY_RC)"
        printf '%s\n' "$FRAME_REC" "$FRAME_PLAY" | eigs_failure_output
    fi

    FRAME_DBG=$(gfx_headless_run 30 env EIGS_GFX_READY=one-frame EIGS_GFX_FONT=/nonexistent-debugger.ttf ./eigenscript "$TESTS_DIR/test_debugger_frame.eigs" 2>&1)
    FRAME_DBG_RC=$?
    TOTAL=$((TOTAL + 1))
    if rc_ok "$FRAME_DBG_RC" "$FRAME_DBG" && grep -qxF 'Debugger pixels OK' <<< "$FRAME_DBG"; then
        PASS=$((PASS + 1))
        echo "  PASS: debugger toolbar, variable headers and chart labels"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: debugger first frame (rc=$FRAME_DBG_RC)"
        printf '%s\n' "$FRAME_DBG" | eigs_failure_output
    fi
elif rc_expect 1 "$FRAME_RC" "$FRAME_OUT" && ! gfx_renderer_required && grep -qxF 'SKIP: renderer unavailable' <<< "$FRAME_OUT"; then
    section_skip "renderer unavailable"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: RGB control (rc=$FRAME_RC)"
    printf '%s\n' "$FRAME_OUT" | eigs_failure_output
fi
rm -rf "$FRAME_TMP"
echo ""
