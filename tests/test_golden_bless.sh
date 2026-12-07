#!/bin/bash
# #1298: golden section transcripts and the runner's --bless <label> mode.
#
# The cases run the REAL runner over a scratch tree whose only fragments are
# plants, so every run selects one planted section through the planner and
# takes seconds. The plants exercise each rule tests/golden_lib.sh states:
#   [zzg1] stdout and stderr, a registered temporary root, and two harness
#          lines (SECTION_TIME, a chunk sentinel) the transcript must omit;
#          PASS text in the program's own output must stay.
#   [zzg2] a transcript keyed by the binary's hosted variant.
#   [zzg3] a command that exits nonzero: bless must refuse.
#   [zzg4] a transcript with no assertion of its own: bless must refuse.
#   [zzg5] a section that skips and writes no transcript: bless must refuse.
#   [zzg6] a section that changes the binary mid-run: bless must refuse.
#   [zzg7] one label printed by two chunks: bless must refuse it as ambiguous.
# The scratch tree has its own copy of src/eigenscript, so [zzg6] changes the
# copy and never the build.
# Usage: bash tests/test_golden_bless.sh --selftest (tools/selftests.txt).
# Exit 0 all cases passed, 1 a case failed, 2 the harness could not run.
set -u
[ "${1:-}" = "--selftest" ] || { echo "usage: $0 --selftest"; exit 2; }
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
[ -x "$ROOT/src/eigenscript" ] || { echo "INSTRUMENT ERROR: build src/eigenscript first"; exit 2; }
WORK=$(mktemp -d "$(dirname "$ROOT")/eigs_1298.XXXXXX") || { echo "INSTRUMENT ERROR: cannot make a scratch directory"; exit 2; }
trap 'rm -rf "$WORK"' EXIT
. "$ROOT/tests/timeout_select.sh" || { echo "INSTRUMENT ERROR: cannot source tests/timeout_select.sh"; exit 2; }
# A runaway bound per runner invocation, not a latency check: one planned
# section takes seconds, and a refusal that silently ran the whole suite
# instead is what this bound stops.
eigs_timeout_select 240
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
# A red golden row keeps its candidate files in a TMPDIR directory for the
# reader; point TMPDIR into the scratch so the planted failures leave nothing.
mkdir -p "$WORK/tmp" && export TMPDIR="$WORK/tmp" || { echo "INSTRUMENT ERROR: cannot make a scratch TMPDIR"; exit 2; }
mkdir -p "$T/tests/golden"
G="$T/tests/golden"
printf 'line one\nline two\n' > "$T/tests/golden_plant_1298.txt"

cat > "$T/tests/sections/zzg1-golden-plant.sh" <<'FRAG'
echo "[zzg1] golden plant: two streams, a temporary root, harness lines (#1298)"
golden_begin
ZZG1_DIR=$(mktemp -d "${TMPDIR:-/tmp}/eigs_zzg1.XXXXXX")
golden_temp_root "$ZZG1_DIR"
{ cat "$TESTS_DIR/golden_plant_1298.txt"; echo "scratch: $ZZG1_DIR/file"
  echo "SECTION_TIME: [zzg1] 0.01"; echo "@@EIGS-CHUNK 12@@"; echo "  PASS: the program's own text"
  echo "a warning on stderr" >&2; } > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZG1_RC=$?
golden_add "plant output"
rm -rf "$ZZG1_DIR"
check "plant exit status" "$ZZG1_RC" "0"
golden_end
echo ""
FRAG
cat > "$T/tests/sections/zzg2-golden-variant.sh" <<'FRAG'
echo "[zzg2] golden plant keyed by hosted variant (#1298)"
golden_begin --by-variant
echo "variant plant" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZG2_RC=$?
golden_add "variant plant"
check "variant plant exit status" "$ZZG2_RC" "0"
golden_end
echo ""
FRAG
cat > "$T/tests/sections/zzg3-golden-failing.sh" <<'FRAG'
echo "[zzg3] golden plant whose command fails (#1298)"
golden_begin
( echo "partial output"; exit 3 ) > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZG3_RC=$?
golden_add "failing plant"
check "failing plant exit status" "$ZZG3_RC" "0"
golden_end
echo ""
FRAG
cat > "$T/tests/sections/zzg4-golden-unasserted.sh" <<'FRAG'
echo "[zzg4] golden plant with no assertion of its own (#1298)"
golden_begin
echo "unasserted output" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"
golden_add "unasserted plant"
golden_end
echo ""
FRAG
cat > "$T/tests/sections/zzg5-golden-skip.sh" <<'FRAG'
echo "[zzg5] golden plant that skips (#1298)"
section_skip "plant: the capability this section needs is absent"
echo ""
FRAG
cat > "$T/tests/sections/zzg6-golden-rebuild.sh" <<'FRAG'
echo "[zzg6] golden plant that changes the binary mid-run (#1298)"
golden_begin
echo "fingerprint plant" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZG6_RC=$?
golden_add "fingerprint plant"
check "fingerprint plant exit status" "$ZZG6_RC" "0"
golden_end
printf '\n' >> ./eigenscript
echo ""
FRAG
for z in a b; do
    printf 'echo "[zzg7] golden plant: one label, two chunks (#1298)"\ncheck "duplicate %s" "1" "1"\necho ""\n' "$z" \
        > "$T/tests/sections/zzg7$z-golden-duplicate.sh"
done
printf '## plant output\nline one\nline two\nscratch: <tmp>/file\n  PASS: the program'"'"'s own text\n' > "$G/zzg1.stdout"
printf '## plant output\na warning on stderr\n' > "$G/zzg1.stderr"

snapshot() {   # name + cksum of every file in the golden dir, dot-files included
    (cd "$G" && for f in * .[!.]*; do [ -f "$f" ] && printf '%s %s\n' "$f" "$(cksum < "$f")"; done) | LC_ALL=C sort
}
runner() {     # runner <args...>: the real runner in the scratch tree, bounded
    (cd "$T/tests" && $EIGS_TMO bash run_all_tests.sh "$@" 2>&1)
}
leftovers() { (cd "$G" && ls -A | grep '^\.bless' || true); }

# 1. Normal mode: the transcript matches its golden. Without golden support in
# the runner nothing below can be measured, so the rest is not run.
out=$(EIGS_SUITE_SECTIONS=zzg1 runner); rc=$?
if [ "$rc" -eq 0 ] && grep -qxF '  PASS: [zzg1] stdout matches tests/golden/zzg1.stdout' <<< "$out" \
   && grep -qxF '  PASS: [zzg1] stderr matches tests/golden/zzg1.stderr' <<< "$out"; then
    ok "[zzg1] matches its golden: temporary root mapped, harness lines omitted, PASS text kept"
else
    bad "[zzg1] did not match its golden (rc=$rc)" "$out"
    echo "  FAIL: the runner has no working golden transcript support; the --bless cases were not run"
    echo "1298 selftest: $PASS passed, $((FAIL + 1)) failed"
    exit 1
fi

# 2-5. Usage errors are refused before anything runs.
usage_refused() {   # usage_refused <what> <args...>
    local what="$1"; shift
    out=$(runner "$@"); rc=$?
    if [ "$rc" -eq 2 ] && ! grep -q 'RESULTS:' <<< "$out"; then
        ok "$what is refused, rc 2, nothing run"
    else
        bad "$what was not refused (rc=$rc)" "$out"
    fi
}
usage_refused "--bless without a label" --bless
usage_refused "--bless with two labels" --bless zzg1 zzg2
usage_refused "an unknown argument" --blessed zzg1
usage_refused "a malformed label" --bless 'zz g1'

# 6. An unknown label, validated against tools/section_plan.sh --chunks.
out=$(runner --bless zz9); rc=$?
if [ "$rc" -eq 2 ] && grep -qF 'no section is labelled [zz9]' <<< "$out" && ! grep -q 'RESULTS:' <<< "$out"; then
    ok "an unknown label is refused, rc 2, nothing run"
else
    bad "an unknown label was not refused (rc=$rc)" "$out"
fi

# 7. A label two chunks print is ambiguous.
out=$(runner --bless zzg7); rc=$?
if [ "$rc" -eq 2 ] && grep -qF 'ambiguous' <<< "$out" && ! grep -q 'RESULTS:' <<< "$out"; then
    ok "a label printed by two chunks is refused as ambiguous, rc 2, nothing run"
else
    bad "an ambiguous label was not refused (rc=$rc)" "$out"
fi

# 8. --bless is one section; another selection is refused, not combined.
out=$(EIGS_SUITE_SECTIONS=zzg1 runner --bless zzg1); rc=$?
if [ "$rc" -eq 2 ] && grep -qF 'EIGS_SUITE_SECTIONS' <<< "$out" && ! grep -q 'RESULTS:' <<< "$out"; then
    ok "--bless with EIGS_SUITE_SECTIONS set is refused, rc 2, nothing run"
else
    bad "--bless with EIGS_SUITE_SECTIONS set was not refused (rc=$rc)" "$out"
fi

# 9. A planted output change fails with a readable diff naming both files,
# and the final tally is still printed.
printf 'line one\nline 2\n' > "$T/tests/golden_plant_1298.txt"
out=$(EIGS_SUITE_SECTIONS=zzg1 runner); rc=$?
if [ "$rc" -eq 1 ] && grep -qxF '  FAIL: [zzg1] stdout differs from tests/golden/zzg1.stdout' <<< "$out" \
   && grep -qxF '    -line two' <<< "$out" && grep -qxF '    +line 2' <<< "$out" \
   && grep -qF "    expected: $G/zzg1.stdout" <<< "$out" && grep -qE '^    actual: +/' <<< "$out" \
   && grep -qxF '  PASS: [zzg1] stderr matches tests/golden/zzg1.stderr' <<< "$out" \
   && grep -qE '^  RESULTS: [0-9]+/[0-9]+ passed, 1 failed' <<< "$out"; then
    ok "a planted output change fails: unified diff, both paths, the tally still printed"
else
    bad "a planted output change did not fail as specified (rc=$rc)" "$out"
fi

# 10. --bless rewrites that section's two files and nothing else.
before=$(snapshot)
out=$(runner --bless zzg1); rc=$?
after=$(snapshot)
changed=$(diff <(printf '%s\n' "$before") <(printf '%s\n' "$after") | sed -n 's/^[<>] \([^ ]*\) .*/\1/p' | LC_ALL=C sort -u | tr '\n' ' ')
if [ "$rc" -eq 0 ] && grep -qxF 'line 2' "$G/zzg1.stdout" && ! grep -qxF 'line two' "$G/zzg1.stdout" \
   && [ "$changed" = "zzg1.stdout " ] && [ -z "$(leftovers)" ]; then
    ok "--bless zzg1 rewrote only tests/golden/zzg1.stdout (stderr unchanged, no other file touched)"
else
    bad "--bless zzg1 (rc=$rc) changed: '$changed' leftovers: '$(leftovers)'" "$out"
fi

# 11. After the bless the section is green again.
out=$(EIGS_SUITE_SECTIONS=zzg1 runner); rc=$?
if [ "$rc" -eq 0 ] && grep -qxF '  PASS: [zzg1] stdout matches tests/golden/zzg1.stdout' <<< "$out"; then
    ok "after --bless the planted change passes"
else
    bad "after --bless the section is still red (rc=$rc)" "$out"
fi

# 12. A variant-keyed transcript is written under the variant's key, then read.
variant=release
"$T/src/eigenscript" -e 'print of (http_route of ["GET", "/v", "v"])' >/dev/null 2>&1 && variant=server
out=$(runner --bless zzg2); rc=$?
out2=$(EIGS_SUITE_SECTIONS=zzg2 runner); rc2=$?
if [ "$rc" -eq 0 ] && [ -f "$G/zzg2.$variant.stdout" ] && [ -f "$G/zzg2.$variant.stderr" ] && [ ! -e "$G/zzg2.stdout" ] \
   && [ "$rc2" -eq 0 ] && grep -qxF "  PASS: [zzg2] stdout matches tests/golden/zzg2.$variant.stdout" <<< "$out2"; then
    ok "a --by-variant transcript is blessed and compared as zzg2.$variant.{stdout,stderr}"
else
    bad "the variant-keyed transcript (bless rc=$rc, run rc=$rc2, variant=$variant)" "$out
$out2"
fi

# 13-16. Bless refuses after a run it cannot trust, and writes nothing.
before=$(snapshot)
refused() {   # refused <label> <what> <reason text>
    out=$(runner --bless "$1"); rc=$?
    if [ "$rc" -eq 1 ] && grep -qF "$3" <<< "$out" && ! ls "$G" | grep -q "^$1\." && [ -z "$(leftovers)" ]; then
        ok "--bless $1 is refused: $2"
    else
        bad "--bless $1 was not refused as '$3' (rc=$rc)" "$out"
    fi
}
refused zzg3 "the section's command exited nonzero" "the section run exited 1"
refused zzg4 "the section executed no assertion of its own" "executed no assertion"
refused zzg5 "the section skipped and wrote no transcript" "wrote no golden transcript"
refused zzg6 "the binary changed during the run" "binary-fingerprint guard"
after=$(snapshot)
if [ "$before" = "$after" ]; then
    ok "the four refusals left every golden file byte-identical"
else
    bad "a refused bless changed the golden directory" "$(diff <(printf '%s\n' "$before") <(printf '%s\n' "$after"))"
fi

echo "1298 selftest: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
