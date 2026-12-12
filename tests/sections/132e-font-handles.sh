echo "[132e] TrueType handles, pixel sizes, file replay and lifetime (#2730)"
check_binary_fingerprint

# A leak in any of these runs is a failure, even on a successful exit.
font_run_clean() {
    local status="$1" output="$2" sanitizer=0
    lsan_classify "$output" || sanitizer=$?
    if [ "$status" -eq 0 ] && [ "$sanitizer" -eq 2 ]; then
        return 0
    fi
    check "font process" "rc=$status, sanitizer=$(lsan_classify_name "$output")" clean
    printf '%s\n' "$output" | eigs_failure_output
    return 1
}

check_font_handles() {
    local dir="$1" font=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf
    local output status
    if [ ! -r "$font" ] && ! gfx_renderer_required; then
        section_skip "font handles need $font"
        return
    fi
    if ! cp "$font" "$dir/test.ttf"; then
        check "copy font fixture" failed ok
        return
    fi

    # Disable default discovery so the new path must use the supplied bytes.
    gfx_headless_run 30 env EIGS_GFX_FONT="$dir/missing.ttf" ./eigenscript --trace "$dir/font.tape" ../tests/fixtures/gfx_font/handles.eigs "$dir/test.ttf" </dev/null >"$dir/record" 2>&1
    status=$?
    output=$(cat "$dir/record")
    font_run_clean "$status" "$output" || return
    if ! gfx_renderer_required && grep -q '^SKIP:' "$dir/record"; then
        section_skip "$(grep '^SKIP:' "$dir/record")"
        return
    fi
    if ! grep -qxF 'font sizes verified' "$dir/record"; then
        check "record two font sizes" "$output" "font sizes verified"
        return
    fi
    check "one taped file read per open" "$(grep -c '^N [0-9][0-9]* read_bytes_buf=' "$dir/font.tape")" 2
    if ! rm "$dir/test.ttf"; then
        check "remove font before replay" failed ok
        return
    fi
    gfx_headless_run 30 env EIGS_GFX_FONT="$dir/missing.ttf" EIGS_REPLAY="$dir/font.tape" EIGS_REPLAY_STRICT=1 ./eigenscript ../tests/fixtures/gfx_font/handles.eigs "$dir/test.ttf" </dev/null >"$dir/replay" 2>&1
    status=$?
    font_run_clean "$status" "$(cat "$dir/replay")" || return
    cmp "$dir/record" "$dir/replay"
    status=$?
    check "font pixels and metrics replay after file deletion (cmp)" "$status" 0

    output=$(gfx_headless_run 60 ./eigenscript ../tests/fixtures/gfx_font/lifetime.eigs "$font" </dev/null 2>&1); status=$?
    font_run_clean "$status" "$output" || return
    check "font errors and handle lifetime" "$output" "5 opens and closes verified"
}
if FONT_DIR=$(mktemp -d /tmp/eigs_font_XXXXXX); then
    check_font_handles "$FONT_DIR"
    rm -rf "$FONT_DIR"
else
    check "create font fixture directory" failed ok
fi
unset FONT_DIR
unset -f check_font_handles font_run_clean
echo ""
