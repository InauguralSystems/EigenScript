echo "[138c] Fractional audio_volume at the mixer output (#3334)"
check_binary_fingerprint
AV_FILE=$(mktemp "${TMPDIR:-/tmp}/eigs_audio_volume.XXXXXX") || exit 1
AV_OUT=$(SDL_AUDIODRIVER=disk SDL_DISKAUDIOFILE="$AV_FILE" $EIGS_TMO ./eigenscript ../tests/fixtures/audio_volume/pcm.eigs </dev/null 2>&1); AV_RC=$?
rm -f "$AV_FILE"
if rc_ok "$AV_RC" "$AV_OUT"; then AV_CLEAN=1; else AV_CLEAN=0; fi
if [ "$AV_CLEAN" = 1 ] && grep -qxF 'All tests passed.' <<< "$AV_OUT"; then
    TOTAL=$((TOTAL + 1))
    PASS=$((PASS + 1))
    echo "  PASS: fractional and clamped gains in signed PCM samples"
elif [ "$AV_CLEAN" = 1 ] && ! gfx_renderer_required && grep -qxF 'SKIP: SDL2 disk audio unavailable' <<< "$AV_OUT"; then
    section_skip "SDL2 disk audio unavailable"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: audio_volume mixer samples (rc=$AV_RC)"
    printf '%s\n' "$AV_OUT" | eigs_failure_output
fi
unset AV_FILE AV_OUT AV_RC AV_CLEAN
echo ""
