echo "[132c] Zero-width glyphs and trailing whitespace on real pixels (#2680, #2681, #2682)"
check_binary_fingerprint

# Each child reports the renderer it actually observed. Require that evidence
# even if its assertions all passed under a different font.
check_text_pixels() {
    local name="$1" renderer="$2" count="$3" rc="$4" output="$5"
    local sanitizer_rc=0
    lsan_classify "$output" || sanitizer_rc=$?
    if [ "$rc" = 0 ] && [ "$sanitizer_rc" = 2 ]; then
        if grep -qxF "Renderer: $renderer" <<< "$output" &&
           grep -qxF "Tests: $count | Pass: $count | Fail: 0" <<< "$output" &&
           grep -qxF 'All tests passed.' <<< "$output"; then
            TOTAL=$((TOTAL + 1))
            PASS=$((PASS + 1))
            echo "  PASS: $name"
            grep -E '^(Renderer:|Kept at exact width:|Tests:)' <<< "$output" | sed 's/^/      /'
            return
        fi
        if ! gfx_renderer_required && grep -qxF 'SKIP: binary built without gfx' <<< "$output"; then
            section_skip "$name: binary built without gfx"
            return
        fi
    fi
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: $name (rc=$rc, expected $renderer)"
    printf '%s\n' "$output" | eigs_failure_output
}

TW_DEJAVU=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
if [ -r "$TW_DEJAVU" ] || gfx_renderer_required; then
    TW_OUT=$(gfx_headless_run 30 env EIGS_GFX_FONT=/nonexistent/eigs-no-font.ttf ./eigenscript ../tests/fixtures/text_whitespace/zero_width.eigs bitmap </dev/null 2>&1); TW_RC=$?
    check_text_pixels "zero-width text with the forced bitmap font" bitmap 4 "$TW_RC" "$TW_OUT"
    TW_OUT=$(gfx_headless_run 30 env EIGS_GFX_FONT="$TW_DEJAVU" ./eigenscript ../tests/fixtures/text_whitespace/zero_width.eigs ttf </dev/null 2>&1); TW_RC=$?
    check_text_pixels "zero-width text with DejaVu Sans" TrueType 10 "$TW_RC" "$TW_OUT"
    TW_OUT=$(gfx_headless_run 60 env EIGS_GFX_FONT="$TW_DEJAVU" ./eigenscript ../tests/fixtures/text_whitespace/trailing.eigs </dev/null 2>&1); TW_RC=$?
    check_text_pixels "25 trailing White_Space characters on four UI surfaces" TrueType 126 "$TW_RC" "$TW_OUT"
else
    section_skip "TrueType zero-width and whitespace pixels: cannot read $TW_DEJAVU"
fi
unset TW_DEJAVU TW_OUT TW_RC
unset -f check_text_pixels
echo ""
