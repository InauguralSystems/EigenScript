echo "[132h] PNG pixels, texture lifetime and replay"
check_binary_fingerprint

image_checks() {
    local dir=$1 fixtures=../tests/fixtures/gfx_image status output
    cp "$fixtures/rgba.png" "$dir/source.png" || { check "copy PNG" failed ok; return; }
    gfx_headless_run 30 ./eigenscript --trace "$dir/image.tape" "$fixtures/pixels.eigs" "$dir/source.png" >"$dir/record" 2>&1
    status=$?
    output=$(cat "$dir/record")
    if [ "$status" != 0 ] || [ "$(lsan_classify_name "$output")" != none ]; then
        check "record PNG" "rc=$status $output" clean
        return
    fi
    if ! gfx_renderer_required && grep -q '^SKIP:' "$dir/record"; then
        section_skip "$(grep '^SKIP:' "$dir/record")"
        return
    fi
    if ! grep -qxF 'Image pixels OK' "$dir/record"; then
        check "render PNG" "$output" "Image pixels OK"
        return
    fi
    rm "$dir/source.png" || { check "delete PNG" failed ok; return; }
    gfx_headless_run 30 env EIGS_REPLAY="$dir/image.tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$fixtures/pixels.eigs" "$dir/source.png" >"$dir/replay" 2>&1
    status=$?
    check "strict replay exit" "$status" 0
    cmp "$dir/record" "$dir/replay"
    status=$?
    check "same pixels and handles after source deletion" "$status" 0

    # Truncate the stream, and separately corrupt the first chunk's CRC.
    head -c 32 "$fixtures/rgba.png" >"$dir/short"
    cp "$fixtures/rgba.png" "$dir/crc"
    printf '\000\000\000\000' | dd of="$dir/crc" bs=1 seek=29 conv=notrunc 2>/dev/null
    output=$(gfx_headless_run 60 ./eigenscript "$fixtures/lifetime.eigs" "$fixtures/rgba.png" "$dir/short" "$dir/crc" "$fixtures/pixels.eigs" 2>&1)
    status=$?
    check "1000 image frees without leaks" "$status" 0
    check "bad PNGs and stale handles" "$output" "Image lifetime OK"
}
IMAGE_DIR=$(mktemp -d) || exit 1
image_checks "$IMAGE_DIR"
rm -rf "$IMAGE_DIR"
unset IMAGE_DIR
unset -f image_checks
echo ""
