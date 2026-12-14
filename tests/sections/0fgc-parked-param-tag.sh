echo "[0fgc] Parked call-env parameter tag (#2754)"
# A recycled call env is live memory, so a call entry that forgets to bind a
# parameter reads whatever the park left there, and no sanitizer can see it.
# Under EIGS_SLOT_CHECKS (every ASan build, and -DEIGS_SLOT_CHECKED) the park
# writes SLOT_PARKED_PARAM_BITS into the parameter slots instead of null, and
# the local and name reads refuse it (src/value_slot.h). tests/test_pool_poison.c
# env-unbound takes a parked env, binds one of two parameters and reads the
# other: it must die with the refusal naming the read site. With the tag write
# removed it prints UNDETECTED and exits 0, which fails here. Builds that compile
# call-env recycling out have nothing parked and skip the plant; release builds
# write no tag and skip it too.
#
# The negative control runs on every build: a body local that one path never
# assigns still reads null, because the tag goes only in parameter slots.
check_binary_fingerprint
TOTAL=$((TOTAL + 1))
__pt_out=$($EIGS_TMO ./eigenscript "$TESTS_DIR/test_parked_param_local_2754.eigs" 2>&1); __pt_rc=$?
if rc_ok "$__pt_rc" "$__pt_out" && [ "$__pt_out" = "$(printf '1\nnull\n1\nnull')" ]; then
    PASS=$((PASS + 1)); echo "  PASS: [0fgc] an unassigned body local still reads null across recycled calls"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: [0fgc] unassigned body local control (rc=$__pt_rc)"
    printf '%s\n' "$__pt_out" | sed 's/^/      /'
fi
__pt_root="$TESTS_DIR/.."
__pt_variant=
for __pt_c in "$__pt_root"/build/*/eigenscript; do
    if [ "$__pt_root/src/eigenscript" -ef "$__pt_c" ]; then
        __pt_variant=$(basename "$(dirname "$__pt_c")"); break
    fi
done
__pt_probe=$(ASAN_OPTIONS=help=1 ./eigenscript --version 2>&1); __pt_probe_rc=$?
if [ "$__pt_probe_rc" -ne 0 ]; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [0fgc] the build-kind probe (--version) exited $__pt_probe_rc"
elif ! grep -q 'AddressSanitizer' <<< "$__pt_probe"; then
    section_skip "[0fgc] not an ASan build -- the parked tag is written only under EIGS_SLOT_CHECKS"
elif [ -z "$__pt_variant" ]; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [0fgc] src/eigenscript is not a hard link to any build/<variant>/eigenscript"
else
    case "$__pt_variant" in
    asan-pool-off|asan-pool-off-callenv)
        section_skip "[0fgc] variant $__pt_variant compiles call-env recycling out -- nothing is parked" ;;
    *)
        TOTAL=$((TOTAL + 1))
        __pt_build=$(make --no-print-directory -C "$__pt_root" pool-poison-test "POOL_POISON_VARIANT=$__pt_variant" 2>&1); __pt_rc=$?
        __pt_bin="$__pt_root/build/$__pt_variant/test_pool_poison"
        if [ "$__pt_rc" -ne 0 ] || [ ! -x "$__pt_bin" ]; then
            FAIL=$((FAIL + 1)); echo "  FAIL: [0fgc] building the plants for $__pt_variant (rc=$__pt_rc)"
            printf '%s\n' "$__pt_build" | sed 's/^/      /'
        else
            PASS=$((PASS + 1)); echo "  PASS: [0fgc] plants built against the $__pt_variant objects"
            TOTAL=$((TOTAL + 1))
            __pt_out=$(ASAN_OPTIONS=detect_leaks=0 $EIGS_TMO "$__pt_bin" env-unbound </dev/null 2>&1); __pt_rc=$?
            # eigs_slot_refuse ends in abort(): SIGABRT, exit 134.
            if rc_expect 134 "$__pt_rc" "$__pt_out" &&
               grep -q '^ARMED env-unbound: ' <<< "$__pt_out" &&
               grep -q '^EigenScript FATAL: env_resolve_chain_ref: an unbound parameter of a recycled call env: slot 0xfffc000000000000 ' <<< "$__pt_out" &&
               ! grep -q '^UNDETECTED' <<< "$__pt_out"; then
                PASS=$((PASS + 1)); echo "  PASS: [0fgc] a skipped parameter bind refuses at the read, naming it"
            else
                FAIL=$((FAIL + 1)); echo "  FAIL: [0fgc] a skipped parameter bind was not refused at the read (rc=$__pt_rc)"
                printf '%s\n' "$__pt_out" | sed 's/^/      /'
            fi
        fi ;;
    esac
fi
unset __pt_out __pt_rc __pt_root __pt_variant __pt_c __pt_probe __pt_probe_rc __pt_build __pt_bin
echo ""
