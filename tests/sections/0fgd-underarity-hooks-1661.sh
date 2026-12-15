echo "[0fgd] #1661-class fixture: under-arity shapes with the unsent-parameter binds off (#2754)"
# #1661 was caught only because its stale pointer happened to hit a list that
# had really been freed. This section keeps the class under test. It builds a
# CLI of the running variant with -DEIGS_TEST_HOOK_UNDERARITY (`make
# underarity-hooks`, src/eigenscript.h), whose call entries skip the binds of
# unsent parameters that #1661 added, runs the tests/test_underarity_1661_*
# shapes against it at three tiers, and compares each cell with the committed
# table tests/underarity_1661_table.txt.
#
# A cell's outcome is read from the detector's own words, not the exit code
# (a failed .eigs assert also exits non-zero):
#   flagged-framepush  the #1666 frame-push check (EIGS_SLOT_CHECKS builds)
#   flagged-tag        the #2754 parked-parameter tag refused at a read
#   flagged-asan       an AddressSanitizer report
#   flagged-ubsan      an UndefinedBehaviorSanitizer report
#   flagged-jitchecked an EIGS_JIT_CHECKED slot witness
#   flagged-vmrange    the VM's own SET_LOCAL/GET_LOCAL slot range refusal
#   crashed            no detector, killed by a signal or the timeout: always red
#   wrong              no detector; the shape's own assert saw a wrong answer
#   silent             no detector, and the shape passed
#   unreached          the shape never made a call entry with a skipped bind
# Any cell that differs from the table fails, and a flagged cell going
# unflagged is named as such. Every reached, unflagged cell must name in the
# table the issue that will flag it. Rows: asan (the asan and asan-server
# variants; it is also the parked-tag build), asan-pool-off, jit-checked.
# Every other variant skips. The row prints how many cells reached a recycled
# call env, and on the asan row each such cell must be flagged; a count of
# zero is printed as such, so a vacuous row is visible.
check_binary_fingerprint
__uh_root="$TESTS_DIR/.."
__uh_table="$TESTS_DIR/underarity_1661_table.txt"
__uh_variant=
for __uh_c in "$__uh_root"/build/*/eigenscript; do
    if [ "$__uh_root/src/eigenscript" -ef "$__uh_c" ]; then
        __uh_variant=$(basename "$(dirname "$__uh_c")"); break
    fi
done
case "$__uh_variant" in
    asan|asan-server) __uh_row=asan ;;
    asan-pool-off|jit-checked) __uh_row=$__uh_variant ;;
    *) __uh_row= ;;
esac
if [ -z "$__uh_row" ]; then
    section_skip "[0fgd] variant '${__uh_variant:-unknown}' has no row in the #1661-class table (rows: asan, asan-server, asan-pool-off, jit-checked)"
else
    TOTAL=$((TOTAL + 1))
    __uh_build=$(make --no-print-directory -C "$__uh_root" underarity-hooks "UNDERARITY_HOOKS_VARIANT=$__uh_variant" 2>&1); __uh_rc=$?
    __uh_bin="$__uh_root/build/$__uh_variant/underarity-hooks/eigenscript"
    if [ "$__uh_rc" -ne 0 ] || [ ! -x "$__uh_bin" ]; then
        FAIL=$((FAIL + 1)); echo "  FAIL: [0fgd] building the test-hooks CLI for $__uh_variant (rc=$__uh_rc)"
        printf '%s\n' "$__uh_build" | sed 's/^/      /'
    else
        PASS=$((PASS + 1)); echo "  PASS: [0fgd] test-hooks CLI built against the $__uh_variant objects (row $__uh_row)"
        __uh_cells=0 __uh_bad=0 __uh_reached=0 __uh_recyc=0 __uh_flagged=0
        __uh_bad_lines=
        for __uh_s in repro:"^ok$" repro_int:"^ok$" \
                      depth:"underarity depth: all passed" \
                      trycatch:"underarity try/catch: all passed" trycatch_int:"underarity try/catch: all passed" \
                      bind:"underarity bind: all passed" \
                      jitcall:"underarity jit call: all passed" \
                      dispatch_eval:"underarity dispatch fallback: all passed"; do
            __uh_shape=${__uh_s%%:*}; __uh_marker=${__uh_s#*:}
            jit_fixture_path "test_underarity_1661_$__uh_shape" || exit 1
            __uh_f="$JIT_FIXTURE_PATH"
            for __uh_tier in default interp jit; do
                case "$__uh_tier" in
                    default) __uh_env= ;;
                    interp) __uh_env=EIGS_JIT_OFF=1 ;;
                    jit) __uh_env=EIGS_JIT_ENTRY_THRESHOLD=1 ;;
                esac
                __uh_out=$(cd "$TESTS_DIR" && ASAN_OPTIONS=detect_leaks=0 $EIGS_TMO env $__uh_env "$__uh_bin" "$__uh_f" </dev/null 2>&1); __uh_rc=$?
                if grep -q '^EigenScript FATAL: frame push: parameter ' <<< "$__uh_out"; then __uh_o=flagged-framepush
                elif grep -q 'an unbound parameter of a recycled call env' <<< "$__uh_out"; then __uh_o=flagged-tag
                elif grep -q 'ERROR: AddressSanitizer' <<< "$__uh_out"; then __uh_o=flagged-asan
                elif grep -q 'runtime error: ' <<< "$__uh_out"; then __uh_o=flagged-ubsan
                elif grep -q '^EIGS_JIT_CHECKED: ' <<< "$__uh_out"; then __uh_o=flagged-jitchecked
                elif grep -qE '^Error [^ ]*: (SET|GET)_LOCAL slot [0-9]+ out of range' <<< "$__uh_out"; then __uh_o=flagged-vmrange
                elif [ "$__uh_rc" -eq 124 ] || [ "$__uh_rc" -ge 128 ]; then __uh_o=crashed
                elif ! grep -q '^UNDERARITY-HOOK: first skipped bind' <<< "$__uh_out"; then
                    if [ "$__uh_rc" -eq 0 ] && grep -q "$__uh_marker" <<< "$__uh_out"; then __uh_o=unreached
                    else __uh_o=broken; fi
                elif [ "$__uh_rc" -eq 0 ] && grep -q "$__uh_marker" <<< "$__uh_out"; then __uh_o=silent
                else __uh_o=wrong; fi
                __uh_r=0
                case "$__uh_o" in unreached|broken) ;; *) __uh_reached=$((__uh_reached + 1)) ;; esac
                case "$__uh_o" in flagged-*) __uh_flagged=$((__uh_flagged + 1)) ;; esac
                if grep -q '^UNDERARITY-HOOK: first skipped bind (recycled=1)' <<< "$__uh_out" ||
                   grep -qE '^UNDERARITY-HOOK: entries=[0-9]+ slots=[0-9]+ recycled=[1-9]' <<< "$__uh_out"; then
                    __uh_r=1; __uh_recyc=$((__uh_recyc + 1))
                fi
                __uh_cells=$((__uh_cells + 1))
                __uh_row_line=$(awk -v r="$__uh_row" -v s="$__uh_shape" -v t="$__uh_tier" \
                    '$1 == r && $2 == s && $3 == t' "$__uh_table")
                __uh_want=$(awk '{print $4}' <<< "$__uh_row_line")
                __uh_issue=$(awk '{print $5}' <<< "$__uh_row_line")
                echo "  CELL: $__uh_row $__uh_shape $__uh_tier $__uh_o (table: ${__uh_want:-none} ${__uh_issue:-}) rc=$__uh_rc recycled=$__uh_r"
                __uh_why=
                if [ -z "$__uh_want" ]; then __uh_why="no table cell"
                elif [ "$__uh_o" = broken ]; then __uh_why="the shape failed without reaching a skipped bind (rc=$__uh_rc)"
                elif [ "$__uh_o" = crashed ]; then __uh_why="the shape crashed or timed out with no detector's words (rc=$__uh_rc)"
                elif [ "$__uh_o" != "$__uh_want" ]; then
                    case "$__uh_want" in
                        flagged-*) case "$__uh_o" in
                                       flagged-*) __uh_why="detector changed: $__uh_want -> $__uh_o" ;;
                                       *) __uh_why="FLAGGED -> UNFLAGGED: $__uh_want -> $__uh_o" ;;
                                   esac ;;
                        *) __uh_why="$__uh_want -> $__uh_o; update the table" ;;
                    esac
                fi
                case "$__uh_o" in
                    silent|wrong) grep -qE '^#[0-9]+$' <<< "$__uh_issue" ||
                        __uh_why="${__uh_why:+$__uh_why; }an unflagged cell names no issue in the table" ;;
                esac
                if [ "$__uh_row" = asan ] && [ "$__uh_r" = 1 ]; then
                    case "$__uh_o" in flagged-*) ;; *) __uh_why="${__uh_why:+$__uh_why; }reached a recycled env and the parked-tag build did not flag it" ;; esac
                fi
                if [ -n "$__uh_why" ]; then
                    __uh_bad=$((__uh_bad + 1))
                    __uh_bad_lines+="      $__uh_row $__uh_shape $__uh_tier: $__uh_why"$'\n'
                    printf '%s\n' "$__uh_out" | tail -n 8 | sed 's/^/        | /'
                fi
            done
        done
        __uh_rows=$(awk -v r="$__uh_row" '$1 == r' "$__uh_table" | wc -l)
        echo "  ROW $__uh_row: $__uh_cells cells, $__uh_reached reached a skipped bind, $__uh_flagged flagged, $__uh_recyc reached a recycled call env"
        [ "$__uh_recyc" -eq 0 ] && echo "  NOTE: [0fgd] no shape reaches a recycled call env with the binds off: vm_take_call_env admits a multi-parameter call only when argc >= param_count, so the row's recycled-env claim holds vacuously"
        TOTAL=$((TOTAL + 1))
        if [ "$__uh_bad" -eq 0 ] && [ "$__uh_rows" -eq "$__uh_cells" ] && [ "$__uh_cells" -eq 24 ]; then
            PASS=$((PASS + 1)); echo "  PASS: [0fgd] row $__uh_row matches the committed table ($__uh_cells cells)"
        else
            FAIL=$((FAIL + 1)); echo "  FAIL: [0fgd] row $__uh_row: $__uh_bad cell(s) off the table, $__uh_rows table cells for $__uh_cells run"
            printf '%s' "$__uh_bad_lines"
        fi
    fi
fi
unset __uh_root __uh_table __uh_variant __uh_c __uh_row __uh_build __uh_rc __uh_bin __uh_cells __uh_bad \
      __uh_reached __uh_recyc __uh_flagged __uh_bad_lines __uh_s __uh_shape __uh_marker __uh_f __uh_tier \
      __uh_env __uh_out __uh_o __uh_r __uh_row_line __uh_want __uh_issue __uh_why __uh_rows
echo ""
