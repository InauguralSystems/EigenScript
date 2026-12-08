#!/usr/bin/env bash
# #1714 / #2698 review: section [132a] counts a pass that could not open a
# renderer as a capability skip. A skip is only as good as the run that
# printed it: a SKIP: line beside a crash or a hard sanitizer report must be a
# FAIL, and a leak-only report must be tallied once, as rc_ok tallies it.
#
# This runs the REAL section file (tests/sections/132a-drums-demo-fit-1714.sh)
# with the runner's own rc_ok and section_skip (cut out of
# tests/run_all_tests.sh verbatim), the real classifier (tests/lsan_classify.sh)
# and the real gfx_renderer_required / gfx_open_reason (cut out of
# tests/gfx_headless.sh). Only two things are stubbed: suite_program_run, which
# prints a planted transcript and returns a planted exit code instead of
# running the driver, and the section's capability probe binary, which prints
# a number so the section takes its ext_gfx path.
#
# Each case is a planted transcript run with EIGS_REQUIRE_GFX_RENDERER unset
# (0) and set (1), and pins the section's counters exactly:
# TOTAL PASS FAIL SKIPPED LEAKED. The section runs two passes (default and
# bitmap font), so every count is per two passes. A case also pins the line
# the section prints for each pass, and whether the section printed the
# driver's transcript: every plant prints one marker line first, and a
# failure must show it, indented, once per pass.
#
# Usage: bash tests/test_drums_demo_fit_skip_1714.sh --selftest
# (tools/selftests.txt). Exit 0 all cases passed, 1 a case failed, 2 the
# harness could not run.
set -u
[ "${1:-}" = "--selftest" ] || { echo "usage: $0 --selftest" >&2; exit 2; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SECTION="$ROOT/tests/sections/132a-drums-demo-fit-1714.sh"
RUNNER="$ROOT/tests/run_all_tests.sh"
HEADLESS="$ROOT/tests/gfx_headless.sh"
CLASSIFY="$ROOT/tests/lsan_classify.sh"
ierr() { echo "drums-demo skip selftest: INSTRUMENT ERROR: $1"; exit 2; }
for f in "$SECTION" "$RUNNER" "$HEADLESS" "$CLASSIFY"; do
    [ -r "$f" ] || ierr "cannot read $f"
done

W=$(mktemp -d "${TMPDIR:-/tmp}/eigs_df_skip.XXXXXX") || ierr "mktemp failed"
trap 'rm -rf "$W"' EXIT HUP INT TERM

# The helpers, verbatim. A cut that finds nothing is an instrument error.
cut_fn() {
    sed -n "/^$1() {\$/,/^}\$/p" "$2"
}
cut_one() {
    cut_fn "$1" "$2" > "$W/$1.sh"
    [ -s "$W/$1.sh" ] || ierr "could not cut $1() out of $2"
}
cut_one rc_ok "$RUNNER"
cut_one section_skip "$RUNNER"
cut_one gfx_renderer_required "$HEADLESS"
cut_one gfx_open_reason "$HEADLESS"

# The probe binary the section runs as ./eigenscript.
mkdir -p "$W/src"
printf '#!/bin/sh\necho 9\n' > "$W/src/eigenscript"
chmod +x "$W/src/eigenscript"

cat > "$W/harness.sh" <<'EOF'
# harness.sh W SECTION CLASSIFY PLANT REQUIRE
W=$1 SECTION=$2 PLANT=$4
. "$3"
for h in rc_ok section_skip gfx_renderer_required gfx_open_reason; do . "$W/$h.sh"; done
TOLERATED_LSAN_REPORTS="$W/ledger"
: > "$TOLERATED_LSAN_REPORTS"
TOTAL=0 PASS=0 FAIL=0 SKIPPED=0 LEAKED=0
if [ "$5" = 1 ]; then export EIGS_REQUIRE_GFX_RENDERER=1; else unset EIGS_REQUIRE_GFX_RENDERER; fi
SKIP_LINE='SKIP: gfx_open failed (no SDL2 renderer)'
UBSAN_LINE='src/vm.c:3:36: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type int'
suite_program_run() {
    echo 'gfx_open: SDL_CreateRenderer failed (planted)'
    case "$PLANT" in
      pass)        printf '%s\n' 'Tests: 12 | Pass: 12 | Fail: 0' 'All tests passed.'; return 0 ;;
      pass-ubsan0) printf '%s\n' 'Tests: 12 | Pass: 12 | Fail: 0' 'All tests passed.' "$UBSAN_LINE"; return 0 ;;
      pass-leak)   printf '%s\n' 'Tests: 12 | Pass: 12 | Fail: 0' 'All tests passed.' '' '==7==ERROR: LeakSanitizer: detected memory leaks' '' \
                       'Direct leak of 8 byte(s) in 1 object(s) allocated from:' '    #0 0x4 in malloc' '' \
                       'SUMMARY: AddressSanitizer: 8 byte(s) leaked in 1 allocation(s).'; return 23 ;;
      skip)        printf '%s\n' "$SKIP_LINE"; return 0 ;;
      skip-ubsan0) printf '%s\n' "$SKIP_LINE" "$UBSAN_LINE"; return 0 ;;
      skip-ubsan1) printf '%s\n' "$SKIP_LINE" "$UBSAN_LINE"; return 1 ;;
      skip-asan)   printf '%s\n' "$SKIP_LINE" '==7==ERROR: AddressSanitizer: heap-use-after-free on address 0x602000000010' \
                       'SUMMARY: AddressSanitizer: heap-use-after-free src/vm.c:9 in f'; return 1 ;;
      skip-segv)   printf '%s\n' "$SKIP_LINE"; return 139 ;;
      skip-leak)   printf '%s\n' "$SKIP_LINE" '' '==7==ERROR: LeakSanitizer: detected memory leaks' '' \
                       'Direct leak of 8 byte(s) in 1 object(s) allocated from:' '    #0 0x4 in malloc' '' \
                       'SUMMARY: AddressSanitizer: 8 byte(s) leaked in 1 allocation(s).'; return 23 ;;
      skip-timeout) printf '%s\n' "$SKIP_LINE"; return 124 ;;
      fail-rc1)    printf '%s\n' 'Tests: 12 | Pass: 11 | Fail: 1'; return 1 ;;
      fail-rc0)    printf '%s\n' 'Tests: 12 | Pass: 11 | Fail: 1'; return 0 ;;
    esac
    echo "harness: unknown plant $PLANT"; return 99
}
cd "$W/src" || exit 2
. "$SECTION" > "$W/section.out" 2>&1
echo "COUNTS $TOTAL $PASS $FAIL $SKIPPED $LEAKED"
EOF

BASH_BIN=${BASH:-bash}
PLANNED=24
echo "PLAN: $PLANNED"
NPASS=0 NFAIL=0
# rcase PLANT REQUIRE "TOTAL PASS FAIL SKIPPED LEAKED" LINE-REGEX TRANSCRIPT WHAT
# TRANSCRIPT is how many times the indented marker line must appear: 2 for a
# failure (once per pass), 0 otherwise.
MARK='^      gfx_open: SDL_CreateRenderer failed [(]planted[)]$'
rcase() {
    local plant=$1 req=$2 want=$3 line=$4 shown=$5 what=$6 out got why=""
    out=$("$BASH_BIN" "$W/harness.sh" "$W" "$SECTION" "$CLASSIFY" "$plant" "$req" 2>&1)
    got=$(sed -n 's/^COUNTS //p' <<< "$out")
    [ "$got" = "$want" ] || why="counts '$got', want '$want'"
    if [ -z "$why" ] && [ "$(grep -cE "$line" "$W/section.out")" != 2 ]; then
        why="want two lines matching /$line/ in the section's output"
    fi
    if [ -z "$why" ] && [ "$(grep -cE "$MARK" "$W/section.out")" != "$shown" ]; then
        why="want the driver's transcript shown $shown times"
    fi
    if [ -z "$why" ]; then
        echo "  PASS: plant=$plant require=$req: $what"
        NPASS=$((NPASS + 1))
    else
        echo "  FAIL: plant=$plant require=$req: $what: $why"
        sed 's/^/      /' "$W/section.out"
        [ -n "$out" ] && printf '%s\n' "$out" | sed 's/^/      harness: /'
        NFAIL=$((NFAIL + 1))
    fi
}
# The descriptions avoid the word in capitals that tools/selftests.sh reads as
# a skipped row.
P='^  PASS: (default|bitmap) font:'
SAN='^  FAIL: (default|bitmap) font: the driver printed a sanitizer report [(]rc='
DEC='^  FAIL: (default|bitmap) font: drums_demo label/thumb render-decode [(]rc='
NEEDS='^  FAIL: [[]132a[]] needs a real SDL renderer here'
CAP='^  SKIP: (default|bitmap) font: SKIP: gfx_open failed'
for req in 0 1; do
    rcase pass         $req "2 2 0 0 0" "$P" 0 "a clean 12/12 run passes"
    rcase pass-ubsan0  $req "2 0 2 0 0" "${SAN}0[)]$" 2 "a UBSan report beside a 12/12 run at exit 0 is a FAIL"
    rcase pass-leak    $req "2 2 0 0 2" "$P" 0 "a leak-only report beside a 12/12 run passes, tallied once per pass"
    rcase skip-ubsan0  $req "2 0 2 0 0" "${SAN}0[)]$" 2 "a UBSan report beside a skip line at exit 0 is a FAIL"
    rcase skip-ubsan1  $req "2 0 2 0 0" "${SAN}1[)]$" 2 "a UBSan report beside a skip line at exit 1 is a FAIL"
    rcase skip-asan    $req "2 0 2 0 0" "${SAN}1[)]$" 2 "an ASan report beside a skip line is a FAIL"
    rcase skip-segv    $req "2 0 2 0 0" '^  FAIL: (default|bitmap) font: the driver died on signal 11 [(]rc=139[)]$' 2 "a crash (exit 139) after a skip line is a FAIL"
    rcase skip-timeout $req "2 0 2 0 0" '^  FAIL: (default|bitmap) font: the driver timed out [(]rc=124[)]$' 2 "a timeout (exit 124) after a skip line is a FAIL"
    rcase fail-rc1     $req "2 0 2 0 0" "${DEC}1[)]$" 2 "a failed assertion at exit 1 is a render-decode FAIL"
    rcase fail-rc0     $req "2 0 2 0 0" "${DEC}0[)]$" 2 "a failed assertion at exit 0 is a render-decode FAIL"
done
rcase skip      0 "0 0 0 2 0" "$CAP" 0 "a clean skip is a capability skip where the renderer is optional"
rcase skip      1 "2 0 2 0 0" "$NEEDS" 0 "a clean skip is a FAIL where the lane owns renderer coverage"
rcase skip-leak 0 "0 0 0 2 2" "$CAP" 0 "a leak-only report beside a skip line is a skip, tallied once per pass"
rcase skip-leak 1 "2 0 2 0 2" "$NEEDS" 0 "a leak-only skip is a FAIL where the lane owns renderer coverage, tallied once per pass"
RUN=$((NPASS + NFAIL))
[ "$RUN" = "$PLANNED" ] || { echo "drums-demo skip selftest: ran $RUN cases, planned $PLANNED"; exit 1; }
echo "drums-demo skip selftest: $NPASS passed, $NFAIL failed"
[ "$NFAIL" = 0 ]
