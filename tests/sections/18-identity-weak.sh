echo "[18identity] Object identity and weak handles"
check_eigs_suite "identity, promotion and cycle collection" test_identity_weak.eigs "All tests passed."

# Identical diagnostics in two runs would also compare equal. Classify
# redirected output before treating it as an expected transcript.
identity_clean_streams() {
    local stream captured status
    for stream in "$@"; do
        captured=$(cat "$stream") || return 1
        status=0
        lsan_classify "$captured" || status=$?
        if [ "$status" -ne 2 ]; then
            printf '%s\n' "$captured" >&2
            return 1
        fi
    done
}

identity_replay() (
    dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$dir"' EXIT
    prog=../tests/test_identity_weak.eigs
    ./eigenscript --trace "$dir/tape" "$prog" > "$dir/live" || exit 1
    grep -Eq '^A [0-9]+ target=null$' "$dir/tape" || exit 1
    grep -Eq '^A [0-9]+ queried=null$' "$dir/tape" || exit 1
    EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$prog" > "$dir/replay" || exit 1
    identity_clean_streams "$dir/live" "$dir/replay" || exit 1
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
        EIGS_GC_DEBUG=1 ./eigenscript "$dir/store.eigs" > "$dir/plain" 2> "$dir/gc-plain" || exit 1
        EIGS_GC_DEBUG=1 ./eigenscript --trace "$dir/tape" "$dir/store.eigs" > "$dir/record" 2> "$dir/gc-record" || exit 1
        grep -Eq '^A [0-9]+ u=<dict:1>$' "$dir/tape" || exit 1
        EIGS_GC_DEBUG=1 EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$dir/store.eigs" > "$dir/replay" 2> "$dir/gc-replay" || exit 1
        identity_clean_streams "$dir/plain" "$dir/record" "$dir/replay" \
            "$dir/gc-plain" "$dir/gc-record" "$dir/gc-replay" || exit 1
        diff -u "$dir/gc-plain" "$dir/gc-record" || exit 1
        diff -u "$dir/gc-plain" "$dir/gc-replay" || exit 1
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

# Count collections instead of timing the runner. A few collections on
# owner loss and shutdown are expected. A pass per promotion is not.
identity_promotions() (
    dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$dir"' EXIT
    cat > "$dir/promote.eigs" <<'EIGS'
holder is {"item": {"k": 2}}
held is weak_ref of holder.item
assert of ((weak_get of held).k == 2)
holder.item is null
print of (weak_get of held)

box is [0, {"k": 3}]
box[1].self is box[1]
h is weak_ref of box[1]
i is 0
loop while i < 100:
    assert of ((weak_get of h).k == 3)
    i is i + 1
box[1] is null
print of (weak_get of h)

# No active binding contains the buffer. After the first collection
# only the closure cycle owns it, and releasing a buffer cannot create
# a cycle candidate. Dropping the closure must invalidate the proof.
define make_owner() as:
    local b is buffer of 1
    local keep is () => b
    return [keep, weak_ref of b]
pair is make_owner of null
owner is pair[0]
handle is pair[1]
pair is null
assert of (owner != null)
i is 0
loop while i < 100:
    assert of (weak_get of handle != null)
    i is i + 1
owner is null
print of (weak_get of handle)

define read_local(local_handle) as:
    local j is 0
    loop while j < 100:
        assert of ((weak_get of local_handle).k == 4)
        j is j + 1

define hold_local() as:
    local t is {"k": 4}
    local wlocal is weak_ref of t
    read_local of wlocal
    return wlocal

expired is hold_local of null
print of (weak_get of expired)
EIGS
    printf 'null\nnull\nnull\nnull\n' > "$dir/expected"
    for EIGS_JIT_OFF in 0 1; do
        export EIGS_JIT_OFF
        EIGS_GC_DEBUG=1 ./eigenscript "$dir/promote.eigs" > "$dir/plain" 2> "$dir/gc" || {
            cat "$dir/gc"
            exit 1
        }
        awk '/^\[gc\] universe / {n++; next} {print; bad=1}
             END {if (bad || n < 1 || n >= 100) {print "collections", n+0; exit 1}}' "$dir/gc" || exit 1
        EIGS_GC_DEBUG=1 ./eigenscript --trace "$dir/tape" "$dir/promote.eigs" > "$dir/record" 2> "$dir/gc-record" || exit 1
        EIGS_GC_DEBUG=1 EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$dir/promote.eigs" > "$dir/replay" 2> "$dir/gc-replay" || exit 1
        identity_clean_streams "$dir/plain" "$dir/record" "$dir/replay" \
            "$dir/gc" "$dir/gc-record" "$dir/gc-replay" || exit 1
        diff -u "$dir/gc" "$dir/gc-record" || exit 1
        diff -u "$dir/gc" "$dir/gc-replay" || exit 1
        for mode in plain record replay; do
            diff -u "$dir/expected" "$dir/$mode" || exit 1
        done
    done
)
identity_out=$(identity_promotions 2>&1)
identity_rc=$?
if rc_ok "$identity_rc" "$identity_out" && [ "$identity_rc" -eq 0 ]; then
    check "weak reads skip redundant collections and clear on owner loss" ok ok
else
    check "weak reads skip redundant collections and clear on owner loss" "rc=$identity_rc $identity_out" ok
fi

identity_events() (
    . "$TESTS_DIR/suite_variant.sh"
    variant=$(suite_binary_variant)
    make -s -C .. WEAK_VARIANT="${variant:-release}" weak-events-test || exit 1
    dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$dir"' EXIT
    printf 'null\n' > "$dir/expected"
    prog="$TESTS_DIR/test_weak_deep.eigs"
    sed 's/i < 100:/i < 1:/' "$prog" > "$dir/once.eigs" || exit 1
    export EIGS_JIT_ENTRY_THRESHOLD=1 EIGS_JIT_ITER_THRESHOLD=1
    for EIGS_JIT_OFF in 0 1; do
        export EIGS_JIT_OFF
        ./eigenscript "$TESTS_DIR/test_weak_worker.eigs" > "$dir/worker" || exit 1
        diff -u "$dir/expected" "$dir/worker" || exit 1
        # Vary only the iteration count. Setup, actual owner loss and
        # shutdown may collect, so compare complete GC transcripts.
        EIGS_GC_DEBUG=1 ./eigenscript "$dir/once.eigs" > "$dir/once" 2> "$dir/base" || exit 1
        EIGS_GC_DEBUG=1 ./eigenscript "$prog" > "$dir/plain" 2> "$dir/gc" || exit 1
        grep -q '^\[gc\] universe ' "$dir/base" || exit 1
        diff -u "$dir/base" "$dir/gc" || exit 1
        EIGS_GC_DEBUG=1 ./eigenscript --trace "$dir/tape" "$prog" > "$dir/record" 2> "$dir/gc-record" || exit 1
        EIGS_GC_DEBUG=1 EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 ./eigenscript "$prog" > "$dir/replay" 2> "$dir/gc-replay" || exit 1
        identity_clean_streams "$dir/once" "$dir/base" "$dir/plain" "$dir/gc" \
            "$dir/record" "$dir/gc-record" "$dir/replay" "$dir/gc-replay" || exit 1
        diff -u "$dir/gc" "$dir/gc-record" || exit 1
        diff -u "$dir/gc" "$dir/gc-replay" || exit 1
        for mode in once plain record replay; do
            diff -u "$dir/expected" "$dir/$mode" || exit 1
        done
    done
)
identity_out=$(identity_events 2>&1)
identity_rc=$?
if rc_ok "$identity_rc" "$identity_out" && [ "$identity_rc" -eq 0 ]; then
    check "weak collection events, temporary promotions and worker loss" ok ok
else
    check "weak collection events, temporary promotions and worker loss" "rc=$identity_rc $identity_out" ok
fi
