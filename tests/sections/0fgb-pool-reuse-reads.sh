echo "[0fgb] Stale reads after pool reuse, per pool-off arm (#1678)"
# Park poisoning ([0fg]) reports a stale read only while the object is parked.
# Once a pool hands the object back out it is live and unpoisoned, so a stale
# read is silent on a pooled ASan build and is a heap-use-after-free only where
# that pool is compiled out. tests/test_pool_poison.c plants one such read per
# pool (num-reuse, env-reuse). The table below says which ASan variant must
# report which read; it is keyed on the variant NAME, so a variant that loses
# its -DEIGS_POOL_OFF_* flag still expects the report and this section fails.
# An ASan variant missing from the table fails too. Release builds skip.
#
# variant                num-reuse  env-reuse
__pr_table='
asan                     silent     silent
asan-server              silent     silent
asan-pool-off            uaf        uaf
asan-pool-off-num        uaf        silent
asan-pool-off-callenv    silent     uaf
'
check_binary_fingerprint
__pr_root="$TESTS_DIR/.."
__pr_variant=
for __pr_c in "$__pr_root"/build/*/eigenscript; do
    if [ "$__pr_root/src/eigenscript" -ef "$__pr_c" ]; then
        __pr_variant=$(basename "$(dirname "$__pr_c")"); break
    fi
done
__pr_probe=$(ASAN_OPTIONS=help=1 ./eigenscript --version 2>&1); __pr_probe_rc=$?
__pr_row=$(awk -v v="$__pr_variant" '$1 == v { print $2, $3 }' <<< "$__pr_table")
if [ "$__pr_probe_rc" -ne 0 ]; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [0fgb] the build-kind probe (--version) exited $__pr_probe_rc"
elif ! grep -q 'AddressSanitizer' <<< "$__pr_probe"; then
    section_skip "[0fgb] not an ASan build -- a stale read of freed memory is reported only under AddressSanitizer"
elif [ -z "$__pr_variant" ]; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [0fgb] src/eigenscript is not a hard link to any build/<variant>/eigenscript"
elif [ -z "$__pr_row" ]; then
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: [0fgb] ASan variant $__pr_variant has no row in this section's table"
else
    TOTAL=$((TOTAL + 1))
    __pr_build=$(make --no-print-directory -C "$__pr_root" pool-poison-test "POOL_POISON_VARIANT=$__pr_variant" 2>&1); __pr_rc=$?
    __pr_bin="$__pr_root/build/$__pr_variant/test_pool_poison"
    if [ "$__pr_rc" -ne 0 ] || [ ! -x "$__pr_bin" ]; then
        FAIL=$((FAIL + 1)); echo "  FAIL: [0fgb] building the plants for $__pr_variant (rc=$__pr_rc)"
        printf '%s\n' "$__pr_build" | sed 's/^/      /'
    else
        PASS=$((PASS + 1)); echo "  PASS: [0fgb] plants built against the $__pr_variant objects"
        read -r __pr_want_num __pr_want_env <<< "$__pr_row"
        for __pr_pair in "num-reuse:$__pr_want_num" "env-reuse:$__pr_want_env"; do
            __pr_mode=${__pr_pair%%:*}; __pr_want=${__pr_pair#*:}
            TOTAL=$((TOTAL + 1))
            __pr_out=$(ASAN_OPTIONS=detect_leaks=0 $EIGS_TMO "$__pr_bin" "$__pr_mode" </dev/null 2>&1); __pr_rc=$?
            __pr_addr=$(sed -n "s/^ARMED $__pr_mode: .*, reading \(0x[0-9a-f]*\)\$/\1/p" <<< "$__pr_out")
            __pr_reused=$(sed -n "s/^ARMED $__pr_mode: .*(reused=\([a-z]*\)), reading .*/\1/p" <<< "$__pr_out")
            __pr_ok=0
            case "$__pr_want" in
            uaf)
                # Freed, not reused: a heap-use-after-free at the planted address.
                if [ "$__pr_rc" -ne 0 ] && [ "$__pr_rc" -ne 124 ] && [ -n "$__pr_addr" ] &&
                   [ "$__pr_reused" = no ] &&
                   grep -q "ERROR: AddressSanitizer: heap-use-after-free on address $__pr_addr " <<< "$__pr_out" &&
                   ! grep -q "^UNDETECTED $__pr_mode" <<< "$__pr_out"; then
                    __pr_ok=1
                fi ;;
            silent)
                # Reused: the pool handed the same object back, so the read
                # lands on a live object and nothing can report it.
                if [ "$__pr_rc" -eq 0 ] && [ -n "$__pr_addr" ] && [ "$__pr_reused" = yes ] &&
                   grep -q "^UNDETECTED $__pr_mode" <<< "$__pr_out" &&
                   ! grep -qE 'AddressSanitizer|runtime error:' <<< "$__pr_out"; then
                    __pr_ok=1
                fi ;;
            esac
            if [ "$__pr_ok" -eq 1 ]; then
                PASS=$((PASS + 1)); echo "  PASS: [0fgb] $__pr_mode on $__pr_variant is $__pr_want (reused=$__pr_reused)"
            else
                FAIL=$((FAIL + 1)); echo "  FAIL: [0fgb] $__pr_mode on $__pr_variant expected $__pr_want (rc=$__pr_rc, reused='$__pr_reused', addr='$__pr_addr')"
                printf '%s\n' "$__pr_out" | sed 's/^/      /'
            fi
        done
    fi
fi
unset __pr_table __pr_root __pr_variant __pr_c __pr_probe __pr_probe_rc __pr_row __pr_build __pr_rc __pr_bin __pr_pair __pr_mode __pr_want __pr_want_num __pr_want_env __pr_out __pr_addr __pr_reused __pr_ok
echo ""
