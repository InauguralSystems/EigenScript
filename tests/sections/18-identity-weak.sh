echo "[18identity] Object identity and weak handles"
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

# Keep this program separate from temporal queries. A tape alone must
# emit the descriptor store without making history a strong owner.
identity_descriptor() (
    dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$dir"' EXIT
    cat > "$dir/store.eigs" <<'EIGS'
t is {"k": 1}
w is weak_ref of t
r is vm_run_bytecode of [1, [25, 0, 0, 27, 1, 0, 40], ["t", "u"]]
r is null
u is null
t is null
print of (weak_get of w)
EIGS
    printf 'null\n' > "$dir/expected"
    for EIGS_JIT_OFF in 0 1; do
        export EIGS_JIT_OFF
        ./eigenscript "$dir/store.eigs" > "$dir/plain" || exit 1
        ./eigenscript --trace "$dir/tape" "$dir/store.eigs" > "$dir/record" || exit 1
        grep -Eq '^A [0-9]+ u=<dict:1>$' "$dir/tape" || exit 1
        EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$dir/store.eigs" > "$dir/replay" || exit 1
        for mode in plain record replay; do
            diff -u "$dir/expected" "$dir/$mode" || exit 1
        done
    done
)
identity_out=$(identity_descriptor 2>&1)
identity_rc=$?
if rc_ok "$identity_rc" "$identity_out" && [ "$identity_rc" -eq 0 ]; then
    check "descriptor stores release weak targets in both tiers and tape modes" ok ok
else
    check "descriptor stores release weak targets in both tiers and tape modes" "rc=$identity_rc $identity_out" ok
fi
