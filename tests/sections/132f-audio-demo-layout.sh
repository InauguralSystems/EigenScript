echo "[132f] Mixer overflow and Arrange track layout on real pixels (#1715, #1716)"
check_binary_fingerprint

check_audio_demo() {
    local demo="$1" count="$2" output status
    output=$(gfx_headless_run 30 ./eigenscript ../tests/fixtures/audio_demos/layout.eigs "$demo" </dev/null 2>&1); status=$?
    if rc_ok "$status" "$output"; then
        if grep -qxF "Tests: $count | Pass: $count | Fail: 0" <<< "$output" &&
           grep -qxF 'All tests passed.' <<< "$output"; then
            check "$demo layout ($count checks)" ok ok
            return
        fi
        if ! gfx_renderer_required && grep -qxE 'SKIP: (no SDL renderer|binary built without gfx)' <<< "$output"; then
            section_skip "$demo: $(grep '^SKIP:' <<< "$output")"
            return
        fi
    fi
    check "$demo layout" "rc=$status, expected $count passing checks" ok
    printf '%s\n' "$output" | eigs_failure_output
}
check_audio_demo mixer_demo 6
check_audio_demo deslan_shell 26
unset -f check_audio_demo
echo ""
