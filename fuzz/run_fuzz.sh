#!/bin/bash
# EigenScript fuzz smoke: edge cases, adversarial inputs and the curated corpus,
# each run once through a libFuzzer target's per-input body under ASan+UBSan,
# built with gcc and a one-input stdin driver. Leak detection is on (#1734): an
# input FAILS on any AddressSanitizer, LeakSanitizer, or UBSan report, or on an
# exit other than 0/1.
#
#   bash fuzz/run_fuzz.sh [--target T] [--plant-leak|--plant-ubsan]
#
#   T = program           (default) fuzz/fuzz_stdin, `make fuzz`: the program
#                         target with both recycling pools on
#   T = program-pool-off  fuzz/fuzz_eigenscript_stdin, `make fuzz-pool-off`:
#                         the same target and smoke with both pools off (#2753)
#   T = json|tape|embed|http  fuzz/fuzz_<T>_stdin, `make fuzz-targets`: every seed
#                         of fuzz/corpus_<T>/ (#2752, #2348)
#
#   --plant-leak   only the planted leak (#1734): one input that really leaks,
#                  which MUST fail
#   --plant-ubsan  only the planted UB (#2097): one input that overflows,
#                  which MUST fail

TARGET=program
PLANT=
while [ $# -gt 0 ]; do
    case "$1" in
        --target) [ $# -ge 2 ] || { echo "usage: --target needs a name"; exit 2; }; TARGET=$2; shift 2 ;;
        --plant-leak|--plant-ubsan) PLANT=$1; shift ;;
        *) echo "usage: bash fuzz/run_fuzz.sh [--target program|program-pool-off|json|tape|embed|http] [--plant-leak|--plant-ubsan]"; exit 2 ;;
    esac
done
case "$TARGET" in
    program) FUZZ=./fuzz/fuzz_stdin; BUILD="make fuzz" ;;
    program-pool-off) FUZZ=./fuzz/fuzz_eigenscript_stdin; BUILD="make fuzz-pool-off" ;;
    json|tape|embed|http) FUZZ=./fuzz/fuzz_${TARGET}_stdin; BUILD="make fuzz-targets" ;;
    *) echo "usage: unknown target '$TARGET'"; exit 2 ;;
esac

cd "$(dirname "$0")/.." || exit 1

if [ ! -x "$FUZZ" ]; then
    echo "Build first: $BUILD"
    exit 1
fi
echo "target: $TARGET ($FUZZ)"

# One classifier for "is this a sanitizer report, and only a leak?", shared
# with the suite. Without it no report would be read and every input would pass.
if ! { . tests/lsan_classify.sh && declare -F lsan_classify >/dev/null; }; then
    echo "FAIL: tests/lsan_classify.sh did not load, so no report could be read"
    exit 1
fi

# The harness's stderr is the fuzzed program's, so ASan writes its report to
# its own file (log_path), read back per input. Appended last, so a caller's
# ASAN_OPTIONS cannot turn leak detection off.
WORK=$(mktemp -d /tmp/fuzz_XXXXXX) || exit 1
trap 'rm -rf "$WORK"' EXIT
export ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}detect_leaks=1:log_path=$WORK/asan"
# GCC's UBSan is a separate runtime and does not honor ASan's log_path. Its
# recoverable diagnostics go to stderr, captured per input below and fed to
# the existing classifier together with ASan's log; one policy decides both.

PASS=0
FAIL=0

# One input, one process. A failing input prints what the sanitizer said.
run_case() {
    local name="$1" rc report
    shift
    rm -f "$WORK"/asan.*
    : > "$WORK/ubsan.stderr"
    if [ "$#" -eq 1 ]; then
        timeout 30 "$FUZZ" < "$1" >/dev/null 2>"$WORK/ubsan.stderr"
    else
        timeout 30 "$FUZZ" "$@" >/dev/null 2>"$WORK/ubsan.stderr"
    fi
    rc=$?
    report=$(cat "$WORK"/asan.* "$WORK/ubsan.stderr" 2>/dev/null)
    lsan_classify "$report"
    case $? in
        0) echo "  FAIL: $name (LeakSanitizer)" ;;
        1) echo "  FAIL: $name (sanitizer report)" ;;
        *) if [ $rc -eq 0 ] || [ $rc -eq 1 ]; then
               PASS=$((PASS + 1))
               return 0
           fi
           echo "  FAIL: $name (exit $rc)" ;;
    esac
    FAIL=$((FAIL + 1))
    if [ -n "$report" ]; then
        printf '%s\n' "$report" | awk 'NR <= 150 || /SUMMARY: /' | sed 's/^/    /'
    fi
}

fuzz_test() {
    printf '%s\n' "$2" > "$WORK/input.eigs"
    run_case "$1" "$WORK/input.eigs"
}

# Like fuzz_test but feeds the input with NO trailing newline — for cases where
# the last byte matters (e.g. #304: a backslash at true end-of-source).
fuzz_test_raw() {
    printf '%s' "$2" > "$WORK/input.eigs"
    run_case "$1" "$WORK/input.eigs"
}

# The verdict line, and the exit status: 1 when any input failed.
finish() {
    echo ""
    echo "============================================"
    echo "  FUZZ: $PASS passed, $FAIL failed"
    echo "============================================"
    [ "$FAIL" -eq 0 ] || exit 1
    exit 0
}

# The plant input: for the program target a call of the plant builtin, for the
# other targets their first seed (the plant fires in the per-input setup of
# fuzz/fuzz_embed_common.h, before the input is read).
plant_input() {
    if [ "$TARGET" = program ] || [ "$TARGET" = program-pool-off ]; then
        printf '%s\n' "$1" > "$WORK/input.eigs"
    else
        local first
        first=$(ls fuzz/corpus_"$TARGET"/* 2>/dev/null | head -1)
        [ -n "$first" ] || { echo "  FAIL: no seed in fuzz/corpus_$TARGET to carry the plant"; FAIL=$((FAIL + 1)); finish; }
        cp "$first" "$WORK/input.eigs"
    fi
}
if [ "$PLANT" = --plant-leak ]; then
    # The plant is bound only under this switch. It allocates a dict and drops
    # it, so the one input below must fail as a leak, through the same
    # run_case as every other input. CI also checks the report names make_dict
    # called from the plant.
    export EIGS_FUZZ_LEAK_PLANT=1
    echo "Plant:"
    plant_input 'fuzz_leak_plant of null'
    run_case "plant: orphaned make_dict" "$WORK/input.eigs"
    finish
fi
if [ "$PLANT" = --plant-ubsan ]; then
    # A recoverable signed overflow must still fail through the same report
    # read-back and classifier as every ordinary fuzz input.
    export EIGS_FUZZ_UBSAN_PLANT=1
    echo "Plant:"
    plant_input 'fuzz_ubsan_plant of null'
    run_case "plant: signed integer overflow" "$WORK/input.eigs"
    finish
fi
# A switch inherited from the caller must not bind the plant in the smoke.
unset EIGS_FUZZ_LEAK_PLANT
unset EIGS_FUZZ_UBSAN_PLANT

# The targets other than the program target run their own seed corpus, every
# file of it, and fail when it is empty.
if [ "$TARGET" != program ] && [ "$TARGET" != program-pool-off ]; then
    echo "=== EigenScript Fuzz Tests: $TARGET seeds ==="
    SEEDS=0
    for f in fuzz/corpus_"$TARGET"/*; do
        [ -f "$f" ] || continue
        SEEDS=$((SEEDS + 1))
        run_case "seed: $(basename "$f")" "$f"
    done
    if [ "$SEEDS" -eq 0 ]; then
        echo "  FAIL: fuzz/corpus_$TARGET ran 0 seeds"
        FAIL=$((FAIL + 1))
    fi
    if [ "$TARGET" = tape ]; then
        # The seed tapes were recorded from fuzz/tape_program.eigs; the target
        # must replay that same program, or the seeds stop feeding its takes.
        if ! "$FUZZ" --print-program 2>/dev/null | cmp -s - fuzz/tape_program.eigs; then
            echo "  FAIL: fuzz/fuzz_tape.c's program differs from fuzz/tape_program.eigs"
            FAIL=$((FAIL + 1))
        fi
    fi
    finish
fi

echo "=== EigenScript Fuzz Tests ==="
python3 fuzz/test_budgets.py "$FUZZ" || exit 1
echo ""

echo "Edge cases:"
fuzz_test "division by zero" 'x is 1 / 0'
fuzz_test "index out of bounds" 'x is [1,2,3][999]'
fuzz_test "type error" 'x is "a" - 5'
fuzz_test "undefined variable" 'x is nonexistent'
fuzz_test "deep parens" "$(python3 -c "print('x is ' + '(' * 200 + '1' + ')' * 200)")"
fuzz_test "nested lists" "$(python3 -c "print('x is ' + '[' * 50 + '1' + ']' * 50)")"
fuzz_test "empty string" ''
fuzz_test "just braces" '{}'
fuzz_test "unmatched open" '['
fuzz_test "unmatched close" ']'
fuzz_test "bare keywords" 'define'
fuzz_test "bare if" 'if'
fuzz_test "bare match" 'match'
fuzz_test "bare try" 'try:'
fuzz_test "bad chars" 'x is @#$%^&'
fuzz_test "null bytes" 'x is "\x00\x01"'
fuzz_test "break outside loop" 'break'
fuzz_test "continue outside loop" 'continue'
fuzz_test "return at top level" 'return 42'
fuzz_test "huge number" 'x is 999999999999999999999999999999999.999'
fuzz_test "missing module" 'import nonexistent_module'
fuzz_test "pipe to non-fn" '1 |> 2 |> 3'
fuzz_test "for on non-list" 'for i in 99:\n    print of i'
fuzz_test "bad quotes" '""""""""""'
fuzz_test "unclosed f-string" 'f"{{{{{{{"'
# #304: backslash at true end-of-source (no trailing newline) — over-read past
# the NUL terminator. Must be refused as an unterminated string, not read past
# the end. fuzz_test_raw keeps the backslash as the final byte.
fuzz_test_raw "string backslash at EOF" '"\'
fuzz_test_raw "f-string backslash at EOF" 'f"\'

echo ""
echo "Adversarial:"
printf '%s\n' '1' > "$WORK/first.eigs"
run_case "cycle collection survives process reuse (#2094)" \
    "$WORK/first.eigs" fuzz/corpus/lambda.eigs
printf '%s\n' 'len is [1]' > "$WORK/rebind.eigs"
printf '%s\n' 'print of (len of [1, 2])' > "$WORK/use-len.eigs"
alone=$($FUZZ "$WORK/use-len.eigs" 2>"$WORK/rebind-alone.stderr")
sequential=$($FUZZ "$WORK/rebind.eigs" "$WORK/use-len.eigs" 2>"$WORK/rebind-sequential.stderr")
if [ "$alone" = 2 ] && [ "$sequential" = 2 ]; then
    PASS=$((PASS + 1))
    echo "  PASS: a root-name rebind does not contaminate the next input (#2094)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: root-name isolation (#2094; alone='$alone', sequential='$sequential')"
    sed 's/^/    /' "$WORK/rebind-sequential.stderr"
fi
fuzz_test "huge string" "$(python3 -c "print('x is \"' + 'A' * 60000 + '\"')")"
fuzz_test "many assignments" "$(python3 -c "print('\\n'.join(['x is ' + str(i) for i in range(1000)]))")"
fuzz_test "deep nesting" "$(python3 -c "print('if 1 == 1:\\n' + '    if 1 == 1:\\n' * 30 + '        x is 1')")"
fuzz_test "big dict" "$(python3 -c "print('x is {' + ', '.join(['\"k' + str(i) + '\": ' + str(i) for i in range(200)]) + '}')")"
fuzz_test "many match cases" "$(python3 -c "print('match 1:\\n' + ''.join(['    case ' + str(i) + ':\\n        x is ' + str(i) + '\\n' for i in range(100)]))")"

echo ""
echo "Corpus seeds:"
SEEDS=0
SPAWN_SEEDS=0
for f in fuzz/corpus/*.eigs; do
    [ -f "$f" ] || continue
    SEEDS=$((SEEDS + 1))
    if grep -q 'spawn of' "$f" && grep -q 'task_spawn' "$f"; then
        SPAWN_SEEDS=$((SPAWN_SEEDS + 1))
    fi
    run_case "seed: $(basename "$f")" "$f"
done
# A spawn/task seed is the smoke's only witness for per-input thread, task and
# channel handles; losing it, or the whole corpus, must not pass quietly.
if [ "$SEEDS" -eq 0 ] || [ "$SPAWN_SEEDS" -eq 0 ]; then
    echo "  FAIL: corpus ran $SEEDS seed(s), $SPAWN_SEEDS with spawn and task_spawn; need at least one of each"
    FAIL=$((FAIL + 1))
fi

echo ""
echo "Process reuse:"
printf 'exit of 3\n' > "$WORK/exit.eigs"
printf 'try:\n    x is nonexistent\ncatch e:\n    print of "caught"\n' > "$WORK/catch.eigs"
printf 'define worker() as:\n    print of "worker-ran"\n    return 7\nh is spawn of worker\nprint of (thread_join of h)\n' > "$WORK/spawn.eigs"
rm -f "$WORK"/asan.*
: > "$WORK/reuse.stderr"
timeout 30 "$FUZZ" "$WORK/exit.eigs" "$WORK/catch.eigs" "$WORK/spawn.eigs" \
    > "$WORK/reuse.stdout" 2> "$WORK/reuse.stderr"
rc=$?
report=$(cat "$WORK"/asan.* "$WORK/reuse.stderr" 2>/dev/null)
lsan_classify "$report"
class=$?
if [ "$rc" -eq 0 ] && [ "$class" -eq 2 ] &&
   grep -qFx 'caught' "$WORK/reuse.stdout" &&
   grep -qFx 'worker-ran' "$WORK/reuse.stdout" &&
   grep -qFx '7' "$WORK/reuse.stdout"; then
    echo "  PASS: exit scope reset preserves later catch and spawn"
    PASS=$((PASS + 1))
else
    echo "  FAIL: exit scope reset (exit $rc, sanitizer class $class)"
    sed 's/^/    /' "$WORK/reuse.stdout" "$WORK/reuse.stderr"
    FAIL=$((FAIL + 1))
fi

finish
