echo "[18weakdead] Weak reads of dead targets"
# Each program drops the last outside owner of a weak target (often after a
# run of reads that proved it live) and prints the read. weak_dead/expected
# holds the output of the always-collect read (2d96b12a) for each program,
# so a skipped collection or a stale proof shows as a live target here. The
# program set is enumerated from the directory and must equal the expected
# file's set, both ways. With the env pool off a called closure's env is
# not parked, so a target it captured dies with the closure:
# weak_dead/expected-pool-off replaces those lines (2d96b12a built with
# EIGS_POOL_OFF prints the same).
. "$TESTS_DIR/suite_variant.sh"
weak_dead_clean() {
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

weak_dead_run() (
    dir=$(mktemp -d) || exit 1
    trap 'rm -rf "$dir"' EXIT
    src="$TESTS_DIR/weak_dead"
    awk -F'\t' '{print $1}' "$src/expected" | sort > "$dir/declared" || exit 1
    awk -F'\t' '{print $1}' "$src/expected-pool-off" | sort | comm -23 - "$dir/declared" > "$dir/stray" || exit 1
    [ -s "$dir/stray" ] && { echo "expected-pool-off names undeclared programs:"; cat "$dir/stray"; exit 1; }
    for f in "$src"/*.eigs; do
        name=$(basename "$f" .eigs)
        [ "$name" = weakmod ] && continue
        printf '%s\n' "$name"
    done | sort > "$dir/found"
    diff -u "$dir/declared" "$dir/found" || exit 1
    # The stack_* programs are generated; the committed copies must match.
    mkdir "$dir/gen" || exit 1
    python3 "$src/gen_stack_shapes.py" "$dir/gen" || exit 1
    for f in "$dir/gen"/*.eigs; do
        cmp -s "$f" "$src/$(basename "$f")" || { echo "stale $(basename "$f")"; exit 1; }
    done
    test "$(ls "$dir/gen" | wc -l)" -eq "$(ls "$src" | grep -c '^stack_.*\.eigs$')" || exit 1
    test -s "$dir/found" || exit 1
    : > "$dir/got"
    # Run copies that mark the program's end on stderr. A collection after
    # the marker belongs to shutdown, which may differ under a tape; the
    # read window ends at the marker.
    mkdir "$dir/run" || exit 1
    cp "$src/weakmod.eigs" "$dir/run/" || exit 1
    while IFS= read -r name; do
        { cat "$src/$name.eigs"; printf 'eprint of "weak-dead-end"\n'; } > "$dir/run/$name.eigs" || exit 1
    done < "$dir/found"
    while IFS= read -r name; do
        for mode in interp jit jit1; do
            case $mode in
                interp) env_args="EIGS_JIT_OFF=1" ;;
                jit) env_args="EIGS_JIT_OFF=0" ;;
                jit1) env_args="EIGS_JIT_OFF=0 EIGS_JIT_ENTRY_THRESHOLD=1 EIGS_JIT_ITER_THRESHOLD=1" ;;
            esac
            # shellcheck disable=SC2086
            $EIGS_TMO env $env_args EIGS_GC_DEBUG=1 ./eigenscript "$dir/run/$name.eigs" > "$dir/out" 2> "$dir/gc" || {
                echo "$name $mode exited nonzero"; cat "$dir/gc"; exit 1; }
            # shellcheck disable=SC2086
            $EIGS_TMO env $env_args EIGS_GC_DEBUG=1 ./eigenscript --trace "$dir/tape" "$dir/run/$name.eigs" > "$dir/rec" 2> "$dir/gc-rec" || exit 1
            # shellcheck disable=SC2086
            $EIGS_TMO env $env_args EIGS_GC_DEBUG=1 EIGS_REPLAY="$dir/tape" EIGS_REPLAY_STRICT=1 \
                ./eigenscript "$dir/run/$name.eigs" > "$dir/rep" 2> "$dir/gc-rep" || exit 1
            weak_dead_clean "$dir/out" "$dir/gc" "$dir/rec" "$dir/gc-rec" "$dir/rep" "$dir/gc-rep" || exit 1
            for stream in gc gc-rec gc-rep; do
                grep -qx 'weak-dead-end' "$dir/$stream" || { echo "$name $mode $stream has no end marker"; exit 1; }
                sed '/^weak-dead-end$/q' "$dir/$stream" > "$dir/$stream.win" || exit 1
            done
            for other in rec rep; do
                cmp -s "$dir/out" "$dir/$other" || { echo "$name $mode $other output differs"; exit 1; }
                cmp -s "$dir/gc.win" "$dir/gc-$other.win" || { echo "$name $mode $other collections differ"; exit 1; }
            done
            printf '%s\t%s\t%s\n' "$name" "$mode" "$(tr '\n' ' ' < "$dir/out")" >> "$dir/got"
        done
    done < "$dir/found"
    cp "$src/expected" "$dir/expected" || exit 1
    case $(make -s --no-print-directory -C .. "print-FLAGS_$(suite_binary_variant)" 2>/dev/null) in
        *-DEIGS_POOL_OFF*)
            awk -F'\t' 'FNR == NR { over[$1] = $0; next } { print ($1 in over) ? over[$1] : $0 }' \
                "$src/expected-pool-off" "$src/expected" > "$dir/expected" || exit 1 ;;
    esac
    awk -F'\t' '{for (m = 0; m < 3; m++) print $1 "\t" (m == 0 ? "interp" : m == 1 ? "jit" : "jit1") "\t" $2}' \
        "$dir/expected" | sort > "$dir/want"
    sort "$dir/got" | diff -u "$dir/want" - || exit 1
    echo "examined $(wc -l < "$dir/found") programs"
)
weak_dead_out=$(weak_dead_run 2>&1)
weak_dead_rc=$?
if rc_ok "$weak_dead_rc" "$weak_dead_out" && [ "$weak_dead_rc" -eq 0 ]; then
    check "dead weak targets read null in every tier and tape mode" ok ok
else
    check "dead weak targets read null in every tier and tape mode" "rc=$weak_dead_rc $weak_dead_out" ok
fi
