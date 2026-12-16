echo "[42readers] Descriptor observer readers from the opcode table"
reader_probe=$(mktemp /tmp/eigs_readers_XXXXXX.eigs) || exit 1
python3 ../tests/descriptor_readers.py > "$reader_probe" || exit 1
EIGS_JIT_OFF=1 check_eigs_suite "binding readers (interpreter)" "$reader_probe" "DESCRIPTOR_READERS_PASS"
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
reader_out=$(EIGS_JIT_DEBUG=1 EIGS_JIT_ENTRY_THRESHOLD=1 $EIGS_TMO ./eigenscript "$reader_probe" </dev/null 2>&1)
reader_rc=$?
golden_check_markers "binding readers (JIT)" "$reader_out"
if rc_ok "$reader_rc" "$reader_out" && grep -q '^DESCRIPTOR_READERS_PASS$' <<< "$reader_out" &&
   { [ "$JIT_BACKEND" = jit-backend=none ] ||
     python3 ../tests/descriptor_readers.py --check-jit <<< "$reader_out" >/dev/null; }; then
    PASS=$((PASS + 1))
    echo "  PASS: binding readers (JIT)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: binding readers (JIT, rc=$reader_rc)"
    printf '%s\n' "$reader_out" | eigs_failure_output
fi
unset reader_rc reader_out
python3 ../tests/descriptor_readers.py --force > "$reader_probe" || exit 1
EIGS_OBS_FORCE=1 EIGS_JIT_ENTRY_THRESHOLD=1 check_eigs_suite "forced name history and empty slots" "$reader_probe" "DESCRIPTOR_READERS_PASS"
rm -f "$reader_probe"
unset reader_probe
