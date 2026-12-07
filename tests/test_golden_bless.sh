#!/bin/bash
# #1298: the runner's --bless <label> mode for golden section transcripts.
# Normal-mode comparison and the runner's argument dispatch are the fast row,
# tests/test_golden_transcript.sh; this one runs the planner (about two calls
# per bless), so tools/selftests.txt keys it on the golden and planner files.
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
#   [zzg8] a normalizer (awk) that dies part-way: bless must refuse, and
#          write no truncated candidate.
#   [zzg9] a section that writes into tests/golden/ itself: bless must refuse
#          before it renames anything.
#   [zzga] a stderr target that cannot be replaced: the stdout target the
#          first rename replaced must be put back.
#   [zzgb] a child script that reports a failed check (FAIL:) and still
#          exits 0: bless must refuse to record the failure as expected.
#   [zzgc] a child script that declares PLAN: 2, runs one check and exits 0:
#          bless must refuse to record the shorter transcript as expected.
# Three cases use the real [42a] instead of a plant: one failed check planted
# in one of its children, and one check of test_report_reserved.sh that
# silently does not run, must each make --bless 42a refuse; and every
# converted step that runs a child script must exit nonzero when one of its
# checks fails.
# The scratch tree has its own copy of src/eigenscript, so [zzg6] changes the
# copy and never the build. docs/ is linked into it because the planner runs
# [42a/47] with [42a], and that section reads docs/TRACE.md.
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
    && ln -s "$ROOT/lib" "$T/lib" && ln -s "$ROOT/docs" "$T/docs" && cp "$ROOT/src/eigenscript" "$T/src/eigenscript" \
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
cat > "$T/tests/sections/zzg8-golden-awk.sh" <<'FRAG'
echo "[zzg8] golden plant whose normalizer dies part-way (#1298)"
golden_begin
printf 'first line\nsecond line\n' > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZG8_RC=$?
golden_add "normalizer plant"
check "normalizer plant exit status" "$ZZG8_RC" "0"
awk() { command awk "$@" | head -n 1; return 2; }
golden_end
unset -f awk
echo ""
FRAG
cat > "$T/tests/sections/zzg9-golden-side-effect.sh" <<'FRAG'
echo "[zzg9] golden plant that writes into tests/golden/ during its run (#1298)"
golden_begin
echo "side effect plant" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZG9_RC=$?
golden_add "side effect plant"
check "side effect plant exit status" "$ZZG9_RC" "0"
golden_end
echo "written by the section" > "$TESTS_DIR/golden/zzg9.note"
echo ""
FRAG
cat > "$T/tests/sections/zzga-golden-rollback.sh" <<'FRAG'
echo "[zzga] golden plant whose stderr target cannot be replaced (#1298)"
golden_begin
echo "new stdout" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZGA_RC=$?
golden_add "rollback plant"
check "rollback plant exit status" "$ZZGA_RC" "0"
golden_end
echo ""
FRAG
cat > "$T/tests/test_golden_zzgb_1298.sh" <<'KID'
#!/bin/bash
# A child that reports a failed check and still exits 0 (#1298).
echo "  PASS: a check that passed"
echo "  FAIL: a check that failed"
echo ""
KID
cat > "$T/tests/sections/zzgb-golden-fail-marker.sh" <<'FRAG'
echo "[zzgb] golden plant: a child reports a failed check and exits 0 (#1298)"
golden_begin
bash "$TESTS_DIR/test_golden_zzgb_1298.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZGB_RC=$?
golden_add "test_golden_zzgb_1298.sh"
check "test_golden_zzgb_1298.sh exit status" "$ZZGB_RC" "0"
golden_end
echo ""
FRAG
cat > "$T/tests/test_golden_zzgc_1298.sh" <<'KID'
#!/bin/bash
# A child that declares two checks, runs one, and exits 0 (#1298).
echo "PLAN: 2"
echo "  PASS: the first planned check"
KID
cat > "$T/tests/sections/zzgc-golden-plan.sh" <<'FRAG'
echo "[zzgc] golden plant: a child runs short of its PLAN and exits 0 (#1298)"
golden_begin
bash "$TESTS_DIR/test_golden_zzgc_1298.sh" > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; ZZGC_RC=$?
golden_add "test_golden_zzgc_1298.sh"
check "test_golden_zzgc_1298.sh exit status" "$ZZGC_RC" "0"
golden_end
echo ""
FRAG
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

# 2. An unknown label, validated against tools/section_plan.sh --chunks.
out=$(runner --bless zz9); rc=$?
if [ "$rc" -eq 2 ] && grep -qF 'no section is labelled [zz9]' <<< "$out" && ! grep -q 'RESULTS:' <<< "$out"; then
    ok "an unknown label is refused, rc 2, nothing run"
else
    bad "an unknown label was not refused (rc=$rc)" "$out"
fi

# 3. A label two chunks print is ambiguous.
out=$(runner --bless zzg7); rc=$?
if [ "$rc" -eq 2 ] && grep -qF 'ambiguous' <<< "$out" && ! grep -q 'RESULTS:' <<< "$out"; then
    ok "a label printed by two chunks is refused as ambiguous, rc 2, nothing run"
else
    bad "an ambiguous label was not refused (rc=$rc)" "$out"
fi

# 4. --bless is one section; another selection is refused, not combined.
out=$(EIGS_SUITE_SECTIONS=zzg1 runner --bless zzg1); rc=$?
if [ "$rc" -eq 2 ] && grep -qF 'EIGS_SUITE_SECTIONS' <<< "$out" && ! grep -q 'RESULTS:' <<< "$out"; then
    ok "--bless with EIGS_SUITE_SECTIONS set is refused, rc 2, nothing run"
else
    bad "--bless with EIGS_SUITE_SECTIONS set was not refused (rc=$rc)" "$out"
fi

# 5. A planted output change (tests/test_golden_transcript.sh shows the red
# run's diff): --bless rewrites that section's two files and nothing else.
printf 'line one\nline 2\n' > "$T/tests/golden_plant_1298.txt"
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

# 6. After the bless the section is green again.
out=$(EIGS_SUITE_SECTIONS=zzg1 runner); rc=$?
if [ "$rc" -eq 0 ] && grep -qxF '  PASS: [zzg1] stdout matches tests/golden/zzg1.stdout' <<< "$out"; then
    ok "after --bless the planted change passes"
else
    bad "after --bless the section is still red (rc=$rc)" "$out"
fi

# 7. A variant-keyed transcript is written under the variant's key, then read.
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

# 8-13. Bless refuses after a run it cannot trust, and writes nothing.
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
refused zzg8 "the normalizer died part-way; no truncated candidate" "could not be normalized"
refused zzgb "a child reported a failed check and exited 0" "[zzgb] stdout records 1 failed check(s)"
refused zzgc "a child ran short of its PLAN and exited 0" "[zzgc] test_golden_zzgc_1298.sh does not meet its plan: 1/2 passed"
after=$(snapshot)
if [ "$before" = "$after" ]; then
    ok "the seven refusals left every golden file byte-identical"
else
    bad "a refused bless changed the golden directory" "$(diff <(printf '%s\n' "$before") <(printf '%s\n' "$after"))"
fi

# 15. The section run itself wrote into tests/golden/: refused before any
# rename, so the section's own two files are not written.
out=$(runner --bless zzg9); rc=$?
if [ "$rc" -eq 1 ] && grep -qF 'tests/golden/ changed during the section run, and only --bless may write it: zzg9.note' <<< "$out" \
   && grep -qF 'refused, nothing written' <<< "$out" && [ ! -e "$G/zzg9.stdout" ] && [ ! -e "$G/zzg9.stderr" ] \
   && [ -z "$(leftovers)" ]; then
    ok "--bless zzg9 is refused before any rename: the run itself changed tests/golden/"
else
    bad "--bless zzg9 was not refused before renaming (rc=$rc)" "$out"
fi
rm -f "$G/zzg9.note" "$G/zzg9.stdout" "$G/zzg9.stderr"

# 16. The second rename fails (its target is a directory): the first target
# is put back byte for byte.
printf 'old stdout\n' > "$G/zzga.stdout"
mkdir -p "$G/zzga.stderr/zzga.stderr"
out=$(runner --bless zzga); rc=$?
if [ "$rc" -eq 1 ] && grep -qF 'FAILED: cannot rename the stderr candidate into tests/golden/; nothing written: tests/golden/zzga.stdout is restored' <<< "$out" \
   && [ "$(cat "$G/zzga.stdout")" = "old stdout" ] && [ -z "$(leftovers)" ]; then
    ok "a failed second rename puts the first target back (tests/golden/zzga.stdout unchanged)"
else
    bad "a failed second rename (rc=$rc, zzga.stdout now: '$(cat "$G/zzga.stdout" 2>&1)')" "$out"
fi
rm -rf "$G/zzga.stdout" "$G/zzga.stderr"

# 17. The review finding's own shape, in the real [42a]: one failed check in
# one child. The child exits nonzero and its FAIL: line is a failed check, so
# --bless 42a is refused and tests/golden/42a.* stay byte-identical. Before,
# the child exited 0 and the bless recorded the FAIL: line as expected output.
kid="$T/tests/test_builtin_overflow.sh"
sed 's/"bXnXnX"$/"bXnXnY"/' "$ROOT/tests/test_builtin_overflow.sh" > "$kid"
if cmp -s "$kid" "$ROOT/tests/test_builtin_overflow.sh"; then
    bad "the planted failed check did not land in tests/test_builtin_overflow.sh (its expected value moved?)"
else
    before=$(snapshot)
    out=$(runner --bless 42a); rc=$?
    after=$(snapshot)
    if [ "$rc" -eq 1 ] && grep -qF "  FAIL: test_builtin_overflow.sh exit status (got '1', expected '0')" <<< "$out" \
       && grep -qF '[42a] stdout records' <<< "$out" && grep -qF 'BLESS [42a]: refused, nothing written' <<< "$out" \
       && [ "$before" = "$after" ] && [ -z "$(leftovers)" ]; then
        ok "--bless 42a is refused when one check of one [42a] child fails; tests/golden/42a.* unchanged"
    else
        bad "--bless 42a with a failed child check (rc=$rc)" "$out
$(diff <(printf '%s\n' "$before") <(printf '%s\n' "$after"))"
    fi
fi
cp "$ROOT/tests/test_builtin_overflow.sh" "$kid"

# 17b. A check of test_report_reserved.sh that silently does not run (the
# blind review's plant: no FAIL: line, every other check passes). Its PLAN: N
# is the population: the child itself exits nonzero, golden_add holds the step
# to its plan, and --bless 42a is refused with tests/golden/42a.* unchanged.
# Before, the bless exited 0 and recorded the 222-check transcript, and the
# next ordinary run was green.
kid="$T/tests/test_report_reserved.sh"
sed "s/^    check('formatter is idempotent', /    0 and check('formatter is idempotent', /" \
    "$ROOT/tests/test_report_reserved.sh" > "$kid"
if cmp -s "$kid" "$ROOT/tests/test_report_reserved.sh"; then
    bad "the planted skipped check did not land in tests/test_report_reserved.sh (its line moved?)"
else
    before=$(snapshot)
    out=$(runner --bless 42a); rc=$?
    after=$(snapshot)
    if [ "$rc" -eq 1 ] && grep -qF "  FAIL: test_report_reserved.sh exit status (got '1', expected '0')" <<< "$out" \
       && grep -qF '[42a] test_report_reserved.sh does not meet its plan' <<< "$out" \
       && grep -qF 'BLESS [42a]: refused, nothing written' <<< "$out" \
       && [ "$before" = "$after" ] && [ -z "$(leftovers)" ]; then
        ok "--bless 42a is refused when one planned check of test_report_reserved.sh does not run; tests/golden/42a.* unchanged"
    else
        bad "--bless 42a with a skipped planned check (rc=$rc)" "$out
$(diff <(printf '%s\n' "$before") <(printf '%s\n' "$after"))"
    fi
fi
cp "$ROOT/tests/test_report_reserved.sh" "$kid"

# 18. Every converted step that runs a child script reports a failed check
# through its exit status, so its exit-status row is a gate. Each child runs
# against a binary whose first invocation crashes (one failed check) and whose
# later ones are the real binary; it must print a FAIL: line and exit nonzero.
# The population is every `bash "$TESTS_DIR/NAME.sh" > "$GOLDEN_STEP_OUT"`
# step in the runner and its fragments; converting another child changes
# KIDS_DECLARED, which is the review.
KIDS_DECLARED=8
K="$WORK/kids"
mkdir -p "$K/src" "$K/tests" || { echo "INSTRUMENT ERROR: cannot make $K"; exit 2; }
cat > "$K/src/eigenscript" <<EOF
#!/bin/sh
# The first invocation after a reset crashes; every later one is the binary.
mkdir "$K/first-call" 2>/dev/null && exit 139
exec "$T/src/eigenscript" "\$@"
EOF
chmod +x "$K/src/eigenscript" || { echo "INSTRUMENT ERROR: cannot make the crash-once binary"; exit 2; }
kids=$(awk 'index($0, "> \"$GOLDEN_STEP_OUT\"") && match($0, /bash "[$]TESTS_DIR\/[A-Za-z0-9_.-]+[.]sh"/) {
        print substr($0, RSTART + 17, RLENGTH - 18) }' "$ROOT/tests/run_all_tests.sh" "$ROOT/tests/sections/"*.sh); arc=$?
kids=$(printf '%s\n' "$kids" | LC_ALL=C sort -u | sed '/^$/d')
found=$(printf '%s\n' "$kids" | sed '/^$/d' | wc -l | tr -d ' ')
offenders=
for kid in $kids; do
    if ! cp "$ROOT/tests/$kid" "$K/tests/$kid"; then offenders="$offenders
$kid: cannot be copied"; continue; fi
    rm -rf "$K/first-call"
    kout=$(cd "$K/src" && unset EIGS EIGS_BIN && $EIGS_TMO bash "$K/tests/$kid" 2>&1); krc=$?
    nfail=$(grep -c -E '^[[:space:]]*FAIL:' <<< "$kout")
    if [ ! -d "$K/first-call" ] || [ "$nfail" -eq 0 ]; then
        offenders="$offenders
$kid: the planted crash was not a failed check (binary called: $([ -d "$K/first-call" ] && echo yes || echo no), FAIL: lines: $nfail, rc=$krc)"
    elif [ "$krc" -eq 0 ]; then
        offenders="$offenders
$kid: reported $nfail failed check(s) and exited 0"
    fi
done
if [ "$arc" -eq 0 ] && [ "$found" -eq "$KIDS_DECLARED" ] && [ -z "$offenders" ]; then
    ok "all $found converted child scripts exit nonzero when one of their checks fails"
else
    bad "converted child scripts (awk rc=$arc, found $found, declared $KIDS_DECLARED)" "$kids$offenders"
fi

echo "1298 selftest: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
