echo "[42readers] Descriptor observer readers from the opcode table"
reader_probe=$(mktemp /tmp/eigs_readers_XXXXXX.eigs) || exit 1
python3 ../tests/descriptor_readers.py > "$reader_probe" || exit 1
EIGS_JIT_OFF=1 check_eigs_suite "binding readers (interpreter)" "$reader_probe" "DESCRIPTOR_READERS_PASS"
EIGS_JIT_ENTRY_THRESHOLD=1 check_eigs_suite "binding readers (JIT)" "$reader_probe" "DESCRIPTOR_READERS_PASS"
python3 ../tests/descriptor_readers.py --force > "$reader_probe" || exit 1
EIGS_OBS_FORCE=1 check_eigs_suite "forced name history and empty slots" "$reader_probe" "DESCRIPTOR_READERS_PASS"
rm -f "$reader_probe"
unset reader_probe
