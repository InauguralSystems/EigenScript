#!/bin/bash
# #1298: golden section transcripts in the runner's normal mode, and the
# runner's argument dispatch. This is the fast half of the golden self-tests:
# tools/selftests.txt keys it on tests/run_all_tests.sh, so it runs on every
# runner change and must stay well under that table's 60 s bound for rows a
# product file triggers. tests/test_golden_bless.sh covers --bless.
#
# The cases run the REAL runner over a scratch tree whose only fragments are
# plants. Most use the elided runner of tests/test_fragment_undefined_helper_
# hq58.sh: the real preamble (tests/golden_lib.sh, the argument dispatch, the
# echo seam, the section close) and everything from the fragment loop on
# ([99p], the epilogue), verbatim, with the inline sections cut out. One case
# runs the same preamble and epilogue in section-plan mode, where fragments are
# inlined, with padding sections for the planner's chunk floor.
#   [zzt1] stdout and stderr, a registered temporary root, two harness lines
#          (SECTION_TIME, a chunk sentinel) the transcript must omit, PASS text
#          in the program's own output kept; then a planted output change.
#   [zzt2] golden_begin without golden_end, and another section after it.
#   [zzt3] golden_begin without golden_end in the run's last section.
#   [zzt4] output written to the step files after the last golden_add.
#   [zzt5] a normalizer (awk) that writes its output and then fails.
#   [zzt6] a command that reports a failed check (FAIL:) and exits 0, under
#          a golden that records the same line.
#   [zzt7] a command that meets its PLAN: N, and one that declares PLAN: 2,
#          runs one check and exits 0, under a golden that records the same.
# Usage: bash tests/test_golden_transcript.sh --selftest (tools/selftests.txt).
# Exit 0 all cases passed, 1 a case failed, 2 the harness could not run.
set -u
[ "${1:-}" = "--selftest" ] || { echo "usage: $0 --selftest"; exit 2; }
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ -x "$ROOT/src/eigenscript" ] || { echo "INSTRUMENT ERROR: build src/eigenscript first"; exit 2; }
WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs_1298t.XXXXXX") || { echo "INSTRUMENT ERROR: cannot make a scratch directory"; exit 2; }
trap 'rm -rf "$WORK"' EXIT
. "$ROOT/tests/timeout_select.sh" || { echo "INSTRUMENT ERROR: cannot source tests/timeout_select.sh"; exit 2; }
# A runaway bound per runner invocation, not a latency check: a refused
# argument that ran the whole suite instead is what it stops.
eigs_timeout_select 30
PASS=0; FAIL=0
ok()  { echo "  PASS: $1"; PASS=$((PASS + 1)); }
bad() { echo "  FAIL: $1"; FAIL=$((FAIL + 1)); printf '%s\n' "${2:-}" | sed 's/^/      /'; }

T="$WORK/tree"
mkdir -p "$T/src" && cp -R "$ROOT/tests" "$ROOT/tools" "$T/" && cp -R "$ROOT/.github" "$T/.github" \
    && ln -s "$ROOT/lib" "$T/lib" && cp "$ROOT/src/eigenscript" "$T/src/eigenscript" \
    || { echo "INSTRUMENT ERROR: cannot build scratch tree"; exit 2; }
unset EIGS_TREE_LOCK_HELD EIGS_PLAN_ACTIVE EIGS_SUITE_SHARD EIGS_SUITE_CHANGED EIGS_SUITE_SECTIONS \
      EIGS_GOLDEN_BLESS_DIR EIGS_GOLDEN_BLESS_LABEL
rm -f "$T/tests/sections/"*.sh
RUNNER="$ROOT/tests/run_all_tests.sh"
first=$(grep -n '^echo "\[' "$RUNNER" | head -1 | cut -d: -f1)
seam=$(grep -n '^# EIGS_SECTION_FRAGMENTS$' "$RUNNER" | cut -d: -f1)
if [ -z "$first" ] || [ -z "$seam" ] || [ "$first" -ge "$seam" ]; then
    echo "INSTRUMENT ERROR: cannot find the first section ($first) or the fragment seam ($seam) in $RUNNER"; exit 2
fi
{ head -n $((first - 1)) "$RUNNER"; tail -n +"$seam" "$RUNNER"; } > "$T/tests/run_full.sh"
# Section-plan mode (case 2) and the usage cases run run_all_tests.sh. The copy
# is the same preamble and epilogue with padding in place of the inline
# sections, as in tests/test_golden_bless.sh: the padding meets the planner's
# chunk floor, and the planner does not parse the real sections, which cut
# case 2's time by about a fifth here (Codex review of #2664).
{
    head -n $((first - 1)) "$RUNNER"
    for ((pad = 0; pad < 400; pad++)); do
        printf 'echo "[zzpad%s] unrelated fixture section"\necho ""\n' "$pad"
    done
    tail -n +"$seam" "$RUNNER"
} > "$T/tests/run_all_tests.sh"
# A red golden row keeps its actual files in a TMPDIR directory for the
# reader; point TMPDIR into the scratch so the planted failures leave nothing
# behind, and so a transcript's scratch directory can be looked for.
mkdir -p "$WORK/tmp" && export TMPDIR="$WORK/tmp" || { echo "INSTRUMENT ERROR: cannot make a scratch TMPDIR"; exit 2; }
G="$T/tests/golden"
mkdir -p "$G"
printf 'line one\nline two\n' > "$T/tests/golden_plant_1298.txt"

run_full() { OUT=$(cd "$T/tests" && $EIGS_TMO bash run_full.sh 2>&1); RC=$?; }
leftover_work() { ls -A "$TMPDIR" | grep '^eigs-golden\.' || true; }
plant() {   # plant <name>...: the scratch tree's fragments are exactly these
    local name
    rm -f "$T/tests/sections/"*.sh
    for name in "$@"; do
        case "$name" in
        zzt1) cat > "$T/tests/sections/zzt1-golden.sh" <<'FRAG'
echo "[zzt1] golden plant: two streams, a temporary root, harness lines (#1298)"
golden_begin
ZZT1_DIR=$(mktemp -d "${TMPDIR:-/tmp}/eigs_zzt1.XXXXXX")
golden_temp_root "$ZZT1_DIR"
{ cat "$TESTS_DIR/golden_plant_1298.txt"; echo "scratch: $ZZT1_DIR/file"
  echo "SECTION_TIME: [zzt1] 0.01"; echo "@@EIGS-CHUNK 12@@"; echo "  PASS: the program's own text"
  echo "a warning on stderr" >&2; } > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZT1_RC=$?
golden_add "plant output"
rm -rf "$ZZT1_DIR"
check "plant exit status" "$ZZT1_RC" "0"
golden_end
echo ""
FRAG
            ;;
        zzt2) cat > "$T/tests/sections/zzt2-golden-open.sh" <<'FRAG'
echo "[zzt2] golden plant whose transcript is never closed (#1298)"
golden_begin
echo "open plant" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZT2_RC=$?
golden_add "open plant"
check "open plant exit status" "$ZZT2_RC" "0"
echo ""
FRAG
            ;;
        zzt2b) cat > "$T/tests/sections/zzt2b-after-open.sh" <<'FRAG'
echo "[zzt2b] the section after a transcript left open (#1298)"
check "the next section runs" "1" "1"
echo ""
FRAG
            ;;
        zzt4) cat > "$T/tests/sections/zzt4-golden-stray.sh" <<'FRAG'
echo "[zzt4] golden plant with output after its last golden_add (#1298)"
golden_begin
echo "recorded" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZT4_RC=$?
golden_add "recorded plant"
check "recorded plant exit status" "$ZZT4_RC" "0"
echo "never recorded" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"
golden_end
echo ""
FRAG
            ;;
        zzt5) cat > "$T/tests/sections/zzt5-golden-awk.sh" <<'FRAG'
echo "[zzt5] golden plant whose normalizer fails after writing its output (#1298)"
golden_begin
echo "normalized" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZT5_RC=$?
golden_add "normalizer plant"
check "normalizer plant exit status" "$ZZT5_RC" "0"
awk() { command awk "$@"; return 2; }
golden_end
unset -f awk
echo ""
FRAG
            ;;
        zzt6) cat > "$T/tests/sections/zzt6-golden-fail-marker.sh" <<'FRAG'
echo "[zzt6] golden plant: a command reports a failed check and exits 0 (#1298)"
golden_begin
command bash -c 'echo "  PASS: a check that passed"; echo "  FAIL: a check that failed"; exit 0' > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZT6_RC=$?
golden_add "fail-marker plant"
check "fail-marker plant exit status" "$ZZT6_RC" "0"
golden_end
echo ""
FRAG
            ;;
        zzt7) cat > "$T/tests/sections/zzt7-golden-plan.sh" <<'FRAG'
echo "[zzt7] golden plant: one command meets its plan, one runs short and exits 0 (#1298)"
golden_begin
{ echo "PLAN: 1"; echo "  PASS: the one planned check"; } > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZT7_MET_RC=$?
golden_add "met plan"
check "met plan exit status" "$ZZT7_MET_RC" "0"
{ echo "PLAN: 2"; echo "  PASS: the first planned check"; } > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZT7_SHORT_RC=$?
golden_add "short plan"
check "short plan exit status" "$ZZT7_SHORT_RC" "0"
golden_end
echo ""
FRAG
            ;;
        esac
    done
}
printf '## plant output\nline one\nline two\nscratch: <tmp>/file\n  PASS: the program'"'"'s own text\n' > "$G/zzt1.stdout"
printf '## plant output\na warning on stderr\n' > "$G/zzt1.stderr"
for z in zzt2 zzt3; do printf '## open plant\nopen plant\n' > "$G/$z.stdout"; printf '## open plant\n' > "$G/$z.stderr"; done
printf '## recorded plant\nrecorded\n' > "$G/zzt4.stdout"; printf '## recorded plant\n' > "$G/zzt4.stderr"
printf '## normalizer plant\nnormalized\n' > "$G/zzt5.stdout"; printf '## normalizer plant\n' > "$G/zzt5.stderr"
printf '## fail-marker plant\n  PASS: a check that passed\n  FAIL: a check that failed\n' > "$G/zzt6.stdout"
printf '## fail-marker plant\n' > "$G/zzt6.stderr"
printf '## met plan\nPLAN: 1\n  PASS: the one planned check\n## short plan\nPLAN: 2\n  PASS: the first planned check\n' > "$G/zzt7.stdout"
printf '## met plan\n## short plan\n' > "$G/zzt7.stderr"

# 1. A transcript matches its golden. Without golden support in the runner
# nothing below can be measured, so the rest is not run.
plant zzt1
run_full
if [ "$RC" -eq 0 ] && grep -qxF '  PASS: [zzt1] stdout matches tests/golden/zzt1.stdout' <<< "$OUT" \
   && grep -qxF '  PASS: [zzt1] stderr matches tests/golden/zzt1.stderr' <<< "$OUT" && [ -z "$(leftover_work)" ]; then
    ok "[zzt1] matches its golden: temporary root mapped, harness lines omitted, PASS text kept"
else
    bad "[zzt1] did not match its golden (rc=$RC, left: $(leftover_work))" "$OUT"
    echo "  FAIL: the runner has no working golden transcript support; the other cases were not run"
    echo "1298 transcript selftest: $PASS passed, $((FAIL + 1)) failed"
    exit 1
fi

# 2. The same section in section-plan mode, where the planner inlines it.
# Planning costs about the same per chunk whatever the chunk holds, and the
# floor keeps 400 of them, so this case takes seconds where the others take a
# fraction of one; on a two-CPU container it passed 30 s. Its bound stays
# below the row's 60 s (tools/selftests.txt), so a runaway here is still named
# as this case and the cases after it still report.
eigs_timeout_select 45
OUT=$(cd "$T/tests" && EIGS_SUITE_SECTIONS=zzt1 $EIGS_TMO bash run_all_tests.sh 2>&1); RC=$?
eigs_timeout_select 30
if [ "$RC" -eq 0 ] && grep -qxF '  PASS: [zzt1] stdout matches tests/golden/zzt1.stdout' <<< "$OUT" \
   && grep -qxF '  PASS: [zzt1] stderr matches tests/golden/zzt1.stderr' <<< "$OUT"; then
    ok "[zzt1] matches its golden in section-plan mode (EIGS_SUITE_SECTIONS)"
else
    bad "[zzt1] in section-plan mode (rc=$RC)" "$OUT"
fi

# 3. A planted output change fails with a readable diff naming both files,
# and the final tally is still printed.
printf 'line one\nline 2\n' > "$T/tests/golden_plant_1298.txt"
run_full
printf 'line one\nline two\n' > "$T/tests/golden_plant_1298.txt"
if [ "$RC" -eq 1 ] && grep -qxF '  FAIL: [zzt1] stdout differs from tests/golden/zzt1.stdout' <<< "$OUT" \
   && grep -qxF '    -line two' <<< "$OUT" && grep -qxF '    +line 2' <<< "$OUT" \
   && grep -qF "    expected: $G/zzt1.stdout" <<< "$OUT" && grep -qE '^    actual: +/' <<< "$OUT" \
   && grep -qxF '  PASS: [zzt1] stderr matches tests/golden/zzt1.stderr' <<< "$OUT" \
   && grep -qE '^  RESULTS: [0-9]+/[0-9]+ passed, 1 failed' <<< "$OUT"; then
    ok "a planted output change fails: unified diff, both paths, the tally still printed"
else
    bad "a planted output change did not fail as specified (rc=$RC)" "$OUT"
fi
rm -rf "$TMPDIR"/eigs-golden.*

# 4-5. A transcript golden_end never closed was never compared: the section
# close fails it, whether the next section or the epilogue closes it, and
# removes its scratch directory.
open_fails() {   # open_fails <label> <what> <expected PASS line or empty>
    if [ "$RC" -eq 1 ] && grep -qF "  FAIL: golden transcript: [$1] golden_begin opened a transcript that golden_end never closed" <<< "$OUT" \
       && grep -qE '^  RESULTS: [0-9]+/[0-9]+ passed, 1 failed' <<< "$OUT" \
       && { [ -z "$3" ] || grep -qxF "$3" <<< "$OUT"; } && [ -z "$(leftover_work)" ]; then
        ok "$2"
    else
        bad "$2 (rc=$RC, left: $(leftover_work))" "$OUT"
    fi
    rm -rf "$TMPDIR"/eigs-golden.*
}
plant zzt2 zzt2b
run_full
open_fails zzt2 "a transcript left open fails when the next section opens" "  PASS: the next section runs"
plant zzt2
sed -i.bak 's/zzt2/zzt3/g' "$T/tests/sections/zzt2-golden-open.sh" && rm -f "$T/tests/sections/zzt2-golden-open.sh.bak"
run_full
open_fails zzt3 "a transcript left open in the run's last section fails when the epilogue closes it" ""

# 6. Output written after the last golden_add is in no transcript.
plant zzt4
run_full
if [ "$RC" -eq 1 ] && grep -qF '  FAIL: golden transcript: [zzt4] output was written to the step files after the last golden_add' <<< "$OUT" \
   && grep -qE '^  RESULTS: [0-9]+/[0-9]+ passed, 1 failed' <<< "$OUT"; then
    ok "output written after the last golden_add fails its section"
else
    bad "output written after the last golden_add did not fail (rc=$RC)" "$OUT"
fi
rm -rf "$TMPDIR"/eigs-golden.*

# 7. A normalizer that fails is not a comparison, even when what it wrote
# happens to match.
plant zzt5
run_full
if [ "$RC" -eq 1 ] && grep -qF '  FAIL: [zzt5] stdout could not be normalized (awk exited 2)' <<< "$OUT" \
   && grep -qF '  FAIL: [zzt5] stderr could not be normalized (awk exited 2)' <<< "$OUT" \
   && ! grep -qF '  PASS: [zzt5] stdout matches' <<< "$OUT"; then
    ok "a normalizer that exits nonzero fails both rows instead of comparing"
else
    bad "a failing normalizer was not reported (rc=$RC)" "$OUT"
fi
rm -rf "$TMPDIR"/eigs-golden.*

# 8. A failed check in a command's own output fails its section although the
# command exited 0 and its golden records the same line (a golden written by
# hand, or copied from the kept actual file): the diff alone would pass it.
plant zzt6
run_full
if [ "$RC" -eq 1 ] && grep -qF '  FAIL: golden transcript: [zzt6] stdout records 1 failed check(s)' <<< "$OUT" \
   && grep -qxF '    3:  FAIL: a check that failed' <<< "$OUT" \
   && grep -qxF '  PASS: [zzt6] stdout matches tests/golden/zzt6.stdout' <<< "$OUT" \
   && grep -qE '^  RESULTS: [0-9]+/[0-9]+ passed, 1 failed' <<< "$OUT"; then
    ok "a transcript that records a failed check fails although it matches its golden"
else
    bad "a recorded failed check was not a failure (rc=$RC)" "$OUT"
fi
rm -rf "$TMPDIR"/eigs-golden.*

# 9. A command that declares PLAN: N is held to it (tools/child_plan.sh), as
# an unconverted section's plan row is: a planned check that never ran fails
# the section although the command exited 0 and its golden records the same
# shorter output. The command that meets its plan is not failed.
plant zzt7
run_full
if [ "$RC" -eq 1 ] && grep -qxF '  FAIL: golden transcript: [zzt7] short plan does not meet its plan: 1/2 passed (PLAN: 2, 1 passed, 0 failed; tools/child_plan.sh)' <<< "$OUT" \
   && ! grep -qF '[zzt7] met plan does not meet' <<< "$OUT" \
   && grep -qxF '  PASS: [zzt7] stdout matches tests/golden/zzt7.stdout' <<< "$OUT" \
   && grep -qE '^  RESULTS: [0-9]+/[0-9]+ passed, 1 failed' <<< "$OUT"; then
    ok "a command that runs short of its PLAN fails although it matches its golden; a met plan passes"
else
    bad "an unmet plan was not a failure, or a met plan was (rc=$RC)" "$OUT"
fi
rm -rf "$TMPDIR"/eigs-golden.*

# 10-13. The runner's one argument is --bless <label>; usage errors are
# refused before anything runs.
plant zzt1
usage_refused() {   # usage_refused <what> <args...>
    local what="$1"; shift
    OUT=$(cd "$T/tests" && $EIGS_TMO bash run_all_tests.sh "$@" 2>&1); RC=$?
    if [ "$RC" -eq 2 ] && ! grep -q 'RESULTS:' <<< "$OUT"; then
        ok "$what is refused, rc 2, nothing run"
    else
        bad "$what was not refused (rc=$RC)" "$OUT"
    fi
}
usage_refused "--bless without a label" --bless
usage_refused "--bless with two labels" --bless zzt1 zzt2
usage_refused "an unknown argument" --blessed zzt1
usage_refused "a malformed label" --bless 'zz t1'

# The review found these branches worked but had no regression coverage.
plant zzt1
python3 -c 'import pathlib,sys; pathlib.Path(sys.argv[1]).unlink()' "$G/zzt1.stderr"
run_full
if [ "$RC" -eq 1 ] && grep -qF 'stderr has no golden file' <<< "$OUT" \
   && grep -qE '^  RESULTS: [0-9]+/[0-9]+ passed, 1 failed' <<< "$OUT"; then
    ok "a missing golden stream fails"
else
    bad "a missing golden stream passed (rc=$RC)" "$OUT"
fi
plant zzt4
sed '/^golden_add /d' "$T/tests/sections/zzt4-golden-stray.sh" > "$WORK/no-add.sh"
cp "$WORK/no-add.sh" "$T/tests/sections/zzt4-golden-stray.sh"
run_full
if [ "$RC" -eq 1 ] && grep -qF 'recorded no command' <<< "$OUT"; then
    ok "golden_end without golden_add fails"
else
    bad "a transcript with no command passed (rc=$RC)" "$OUT"
fi

plant zzt1
printf '## plant output\na warning on stderr\n' > "$G/zzt1.stderr"
sed 's/check "plant exit status" "$ZZT1_RC" "0"/golden_skip "fixture capability absent"/' "$T/tests/sections/zzt1-golden.sh" > "$WORK/skip.sh"
cp "$WORK/skip.sh" "$T/tests/sections/zzt1-golden.sh"
run_full
if [ "$RC" -eq 0 ] && grep -qF 'matches availability evidence' <<< "$OUT" \
   && ! grep -qF '  PASS: [zzt1]' <<< "$OUT"; then
    ok "matching availability evidence is uncounted in a skipped section"
else
    bad "skip evidence was counted as product coverage (rc=$RC)" "$OUT"
fi

# Availability evidence records no assertion, so --bless refuses it (the HTTP
# sections' release transcripts are evidence). A changed or missing evidence
# file names the copy of the kept actual file that updates it, never --bless,
# and running that copy makes the evidence match.
evidence_hint() {   # evidence_hint <what>: the run before it printed the hint
    local cmd
    cmd=$(awk '/^    (if the new output is right|to create it): cp / { sub(/^    [^:]*: /, ""); print; exit }' <<< "$OUT")
    if [ "$RC" -eq 1 ] && [ -n "$cmd" ] && ! grep -qF -- '--bless zzt1' <<< "$OUT" && eval "$cmd"; then
        run_full
        if [ "$RC" -eq 0 ] && grep -qF 'stdout matches availability evidence' <<< "$OUT"; then
            ok "$1"; return
        fi
    fi
    bad "$1 (rc=$RC)" "$OUT"
}
printf '## plant output\nother evidence\n' > "$G/zzt1.stdout"
run_full
evidence_hint "changed availability evidence names the copy that updates it, not --bless"
python3 -c 'import pathlib,sys; pathlib.Path(sys.argv[1]).unlink()' "$G/zzt1.stdout"
run_full
evidence_hint "missing availability evidence names the copy that creates it, not --bless"
rm -rf "$TMPDIR"/eigs-golden.*

# --golden-candidate is the bless driver's private step: the label's section
# writes candidates instead of comparing, so its run exits 0 whatever the
# output. Only a bless work directory (tests/golden/.bless.*) may receive them.
plant zzt1
printf '## plant output\nnot this output\n' > "$G/zzt1.stdout"
mkdir -p "$WORK/candidate"
OUT=$(cd "$T/tests" && $EIGS_TMO bash run_all_tests.sh --golden-candidate zzt1 "$WORK/candidate" 2>&1); RC=$?
if [ "$RC" -eq 2 ] && ! grep -q 'RESULTS:' <<< "$OUT" && [ -z "$(ls -A "$WORK/candidate")" ]; then
    ok "--golden-candidate outside a bless work directory is refused, rc 2, nothing run"
else
    bad "--golden-candidate ran outside a bless work directory (rc=$RC)" "$OUT"
fi

echo "1298 transcript selftest: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
