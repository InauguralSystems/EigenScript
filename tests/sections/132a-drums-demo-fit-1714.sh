# [132a] #1714: examples/drums_demo.eigs, run unchanged under the real SDL
# renderer (dummy video driver), decoded by gfx_read. Check the demo
# buttons, pattern selector and BPM value at their shipped widths, W and @ at either side
# of the minimum-width threshold, and the 60px Random regression. Its
# label pixels must be those of the whole label or a prefix of it ending in
# "...", and the Swing slider's thumb must be whole and inside its track at
# the minimum and the maximum. Two passes: DejaVu Sans where its file is
# installed (required on renderer-owning lanes), else optional lanes use
# default font discovery; and the bitmap font, forced by an
# unreadable EIGS_GFX_FONT (pinned R...). A pass that
# cannot open a renderer is a capability skip, or a FAIL where the lane owns
# renderer coverage (#1609, gfx_renderer_required). A skip counts only when
# rc_ok accepts the run: a SKIP: line beside a crash or a hard sanitizer
# report is a FAIL. The capability probe is judged the same way: a probe that
# crashed or printed a hard sanitizer report fails the section, and its
# transcript is shown (#2698 review).
DF_DEJAVU=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
DF_PROBE_FILE=$(mktemp /tmp/eigs_df_probe_XXXXXX.eigs)
# A build without ext_gfx has no gfx_text_width. The probe catches that, so a
# clean probe exits 0 with or without it, and rc_ok can judge its run.
printf 'try:\n    print of (gfx_text_width of ["m", 1])\ncatch problem:\n    print of problem.message\n' > "$DF_PROBE_FILE"
DF_PROBE_OUT=$(./eigenscript "$DF_PROBE_FILE" 2>&1); DF_PROBE_RC=$?
rm -f "$DF_PROBE_FILE"
echo "[132a] drums_demo on real pixels: toolbar labels, minimum widths, whole slider thumb (#1714, #2704)"
if ! rc_ok "$DF_PROBE_RC" "$DF_PROBE_OUT"; then
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: [132a] the gfx capability probe did not run cleanly (rc=$DF_PROBE_RC)"
    printf '%s\n' "$DF_PROBE_OUT" | sed 's/^/      /'
elif ! grep -q "undefined variable" <<< "$DF_PROBE_OUT"; then
    for DF_FONT in default bitmap; do
        if [ "$DF_FONT" = bitmap ]; then
            DF_OUT=$(suite_program_run test_drums_demo_fit_gfx.eigs gfx_headless_run 30 env EIGS_GFX_FONT=/nonexistent-font-1714.ttf EIGS_1714_FONT=bitmap ./eigenscript ../tests/test_drums_demo_fit_gfx.eigs 2>&1); DF_RC=$?
        elif [ -r "$DF_DEJAVU" ] || gfx_renderer_required; then
            # Default discovery tries DejaVu Sans first; forcing it names
            # the font, so the driver can pin the label it draws (Rand...).
            DF_OUT=$(suite_program_run test_drums_demo_fit_gfx.eigs gfx_headless_run 30 env EIGS_GFX_FONT="$DF_DEJAVU" EIGS_1714_FONT=dejavu ./eigenscript ../tests/test_drums_demo_fit_gfx.eigs 2>&1); DF_RC=$?
        else
            DF_OUT=$(suite_program_run test_drums_demo_fit_gfx.eigs gfx_headless_run 30 ./eigenscript ../tests/test_drums_demo_fit_gfx.eigs 2>&1); DF_RC=$?
        fi
        # rc_ok decides once per pass: it tallies a leak-only report each time
        # it is asked. Both the pass and the skip need it, so a crash or a
        # hard sanitizer report beside a SKIP: line is a FAIL (#2698 review).
        if rc_ok "$DF_RC" "$DF_OUT"; then DF_CLEAN=1; else DF_CLEAN=0; fi
        if [ "$DF_CLEAN" = 1 ] && grep -qxF "Tests: 23 | Pass: 23 | Fail: 0" <<< "$DF_OUT" \
           && grep -qxF "All tests passed." <<< "$DF_OUT"; then
            TOTAL=$((TOTAL + 1))
            PASS=$((PASS + 1))
            echo "  PASS: $DF_FONT font: whole toolbar labels, pattern selector and BPM, one-glyph minimum widths, and whole Swing thumb"
            grep -E '^(font:|Random button label (drawn|pin):|Swing thumb at)' <<< "$DF_OUT" | sed 's/^/      /'
        elif [ "$DF_CLEAN" = 1 ] && grep -q "^SKIP:" <<< "$DF_OUT"; then
            df_skip_line=$(grep "^SKIP:" <<< "$DF_OUT" | head -1)
            if gfx_renderer_required; then
                TOTAL=$((TOTAL + 1))
                FAIL=$((FAIL + 1))
                echo "  FAIL: [132a] needs a real SDL renderer here (EIGS_REQUIRE_GFX_RENDERER=$EIGS_REQUIRE_GFX_RENDERER), but the $DF_FONT-font pass skipped ($df_skip_line): $(gfx_open_reason "$DF_OUT")"
            else
                section_skip "$DF_FONT font: $df_skip_line"
            fi
        else
            TOTAL=$((TOTAL + 1))
            FAIL=$((FAIL + 1))
            # Name what the transcript shows. lsan_classify_name does not
            # tally, so asking it here leaves rc_ok's one count alone.
            if [ "$(lsan_classify_name "$DF_OUT")" = hard ]; then
                df_why="the driver printed a sanitizer report"
            elif [ "$DF_RC" = 124 ]; then
                df_why="the driver timed out"
            elif [ "$DF_RC" = 125 ]; then
                df_why="gfx_headless_run could not start the driver"
            elif [ "$DF_RC" -gt 128 ]; then
                df_why="the driver died on signal $((DF_RC - 128))"
            else
                df_why="drums_demo label/thumb render-decode"
            fi
            echo "  FAIL: $DF_FONT font: $df_why (rc=$DF_RC)"
            printf '%s\n' "$DF_OUT" | sed 's/^/      /'
        fi
    done
elif gfx_renderer_required; then
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: [132a] needs a real SDL renderer here (EIGS_REQUIRE_GFX_RENDERER=$EIGS_REQUIRE_GFX_RENDERER), but the binary was built without EIGENSCRIPT_EXT_GFX"
else
    section_skip "binary built without EIGENSCRIPT_EXT_GFX"
fi
unset DF_PROBE_OUT DF_PROBE_RC DF_FONT DF_OUT DF_RC DF_CLEAN df_skip_line df_why DF_DEJAVU
echo ""
