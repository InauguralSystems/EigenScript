echo "[18q] Mutable queues, packed bytes and taped physical paths"
check_eigs_suite "stable heap and mutable ends" test_mutable_queue.eigs "All tests passed."
check_eigs_suite "checked packed bytes" test_byte_buffer.eigs "All tests passed."

check_physical_path() (
    dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$dir"' EXIT
    dir=$(cd "$dir" && pwd -P) || exit 1
    mkdir -p "$dir/target/sub" "$dir/other/sub" || exit 1
    ln -s target "$dir/link" || exit 1
    cat > "$dir/program.eigs" <<'EIGS'
root is (args of null)[0]
print of (realpath of (root + "/link/./sub/.."))
for path in [root + "/missing", root + (chr of 0)]:
    try:
        print of (realpath of path)
    catch e:
        print of e.kind
dest is root + "/bytes"
data is byte_buffer of ([0, 65, 255])
print of (write_bytes of [dest, data])
print of ((byte_buffer of (read_bytes of dest)) == data)
EIGS
    printf '%s\nio\nvalue\n3\ntrue\n' "$dir/target" > "$dir/expected"
    ./eigenscript --trace "$dir/tape" "$dir/program.eigs" "$dir" > "$dir/live" || exit 1
    diff -u "$dir/expected" "$dir/live" || exit 1
    printf '\000A\377' > "$dir/payload"
    cmp "$dir/payload" "$dir/bytes" || exit 1
    rm "$dir/link" "$dir/bytes" || exit 1
    ln -s other "$dir/link" || exit 1
    mkdir "$dir/missing" || exit 1
    EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$dir/program.eigs" "$dir" > "$dir/replay" || exit 1
    cmp "$dir/live" "$dir/replay" && [ ! -e "$dir/bytes" ]
)
physical_out=$(check_physical_path 2>&1)
physical_rc=$?
if rc_ok "$physical_rc" "$physical_out" && [ "$physical_rc" -eq 0 ]; then
    check "realpath and byte I/O replay" ok ok
else
    check "realpath and byte I/O replay" "rc=$physical_rc $physical_out" ok
fi
unset physical_out physical_rc
