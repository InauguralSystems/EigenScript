echo "[18-identity] Object identity and weak handles"
check_eigs_suite "identity, promotion and cycle collection" test_identity_weak.eigs "All tests passed."

identity_replay() (
    dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$dir"' EXIT
    prog=../tests/test_identity_weak.eigs
    ./eigenscript --trace "$dir/tape" "$prog" > "$dir/live" || exit 1
    grep -Eq '^A [0-9]+ target=null$' "$dir/tape" || exit 1
    grep -Eq '^A [0-9]+ queried=null$' "$dir/tape" || exit 1
    EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$prog" > "$dir/replay" || exit 1
    cmp "$dir/live" "$dir/replay"
)
identity_out=$(identity_replay 2>&1)
identity_rc=$?
if rc_ok "$identity_rc" "$identity_out" && [ "$identity_rc" -eq 0 ]; then
    check "identity keys and weak reads replay byte-for-byte" ok ok
else
    check "identity keys and weak reads replay byte-for-byte" "rc=$identity_rc $identity_out" ok
fi
