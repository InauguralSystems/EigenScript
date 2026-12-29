echo "[132i] SDL video driver and replay without a window (#3406)"
check_binary_fingerprint

check_gfx_driver() {
    local tape=$1 program=../tests/fixtures/gfx_driver/window.eigs output status
    output=$(gfx_headless_run 30 ./eigenscript --trace "$tape" "$program" 2>&1)
    status=$?
    if ! rc_ok "$status" "$output"; then
        check "record video driver" "rc=$status $output" clean
        return
    fi
    if ! gfx_renderer_required && grep -qxE 'SKIP: built without gfx|opened=false driver=null' <<< "$output"; then
        section_skip "no SDL renderer"
        return
    fi
    if ! grep -qxF 'opened=true driver=dummy' <<< "$output"; then
        check "dummy video driver" "$output" "opened=true driver=dummy"
        return
    fi
    check "driver records before, during and after the window" \
        "$(sed -n 's/^N [0-9][0-9]* gfx_driver=//p' "$tape")" $'null\n"dummy"\nnull'

    # gfx_open fails in both runs. Only replay should return a driver.
    output=$(gfx_headless_run 30 env SDL_VIDEODRIVER=eigs-missing-driver ./eigenscript "$program" 2>&1)
    status=$?
    check_program_status "failed open leaves no driver" "$status" "$output" "opened=false driver=null"

    output=$(gfx_headless_run 30 env SDL_VIDEODRIVER=eigs-missing-driver EIGS_REPLAY="$tape" \
        EIGS_REPLAY_STRICT=1 ./eigenscript "$program" 2>&1)
    status=$?
    check_program_status "replay driver after failed open" "$status" "$output" "opened=false driver=dummy"
}
GFX_DRIVER_TAPE=$(mktemp) || exit 1
check_gfx_driver "$GFX_DRIVER_TAPE"
rm -f "$GFX_DRIVER_TAPE"
unset GFX_DRIVER_TAPE
unset -f check_gfx_driver
echo ""
