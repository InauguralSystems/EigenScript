#!/usr/bin/env bash
# #1609: a lane that OWNS real-renderer coverage must go red when SDL cannot be
# loaded or initialised, instead of reading green on a skip or a NOTE.
#
# The owners set EIGS_REQUIRE_GFX_RENDERER=1 on their suite step (ci.yml:
# linux / gcc + clang, which run the release profile, and the asan + ubsan
# shards). There, [132] (UI containment render-decode oracle), [133] (gfx
# argument-type guards, whose pixel proof needs a renderer) and [137] (the
# ext_gfx ASan/LSan corpus, where its owner runs it: tools/gfx137_once.sh) FAIL
# when no renderer opened. Every other lane keeps its capability skip or NOTE.
#
# This file plants the missing dependency through the REAL code rather than a
# copy of its logic:
#
#   the plant   a directory holding EMPTY libSDL2-2.0.so.0 and libSDL2.so,
#               put first on LD_LIBRARY_PATH for the child only. The dynamic
#               loader finds the empty file first and dlopen fails ("file too
#               short"), so gfx_open reports "cannot load libSDL2", exactly as
#               on a host with no SDL2. Inert: nothing outside the scratch
#               directory changes, and it is deleted on exit.
#   [132]/[133] the runner's own blocks, cut out of tests/run_all_tests.sh and
#               run with the runner's own helpers against the real binary.
#               A required-renderer run also invokes the real suite entry point.
#               [133] is a golden transcript (#1298): its block runs with
#               tests/golden_lib.sh and compares with the checked-in goldens.
#   [137]       the runner's own block; its child is tests/test_asan_gfx.sh's
#               own renderer probe (the file's tail, run as written) against
#               the release binary. The ASan build, the leak controls and the
#               corpus are left out: they cost minutes and do not decide
#               whether a renderer opened.
#
# Each section runs three ways: required with SDL hidden (must FAIL, naming
# the switch and the loader's reason), required with SDL restored (must PASS
# with the real-renderer population), and NOT required with SDL hidden (must
# keep the old skip or NOTE: that run shows the switch, not the plant, is what
# turns the section red). [133] records many rows, so its red case is a
# differential against that last run: the switch adds exactly one row, the
# FAIL, and every other row keeps its verdict. [133] also runs a fourth way,
# with SDL loaded and its audio device refused (SDL_AUDIO_DEVICE_NAME names a
# device the dummy driver does not have), which is the gfx10 expectation.
# A fifth run makes the loaded SDL fail video initialization (#2679).
# Its FAIL must quote the driver's diagnostic and offer no bless.
# The successful runs must compare every tests/golden/133.* file. A golden
# that no case compares fails here. Two static cases read
# ci.yml: the owner suite steps carry the switch, and a copy with one owner's
# switch removed is caught.
#
# Usage: bash tests/test_gfx_renderer_required_1609.sh --selftest
# (tools/selftests.txt). Host requirement: Linux (the plant is an ELF loader
# property, and gfx_open loads only the Linux SONAMEs) with an SDL2 runtime that
# opens a dummy window (Debian/Ubuntu: libsdl2-2.0-0). The PR self-test job
# runs in the dev image, which has it; the nightly self-test job installs it.
# Anywhere else this is an instrument error, never a skip or a pass.
# Exit 0 all cases passed, 1 a case failed, 2 the harness could not run.
set -u
[ "${1:-}" = "--selftest" ] || { echo "usage: $0 --selftest" >&2; exit 2; }
ROOT=$(cd "$(dirname "$0")/.." && pwd)
RUNNER="$ROOT/tests/run_all_tests.sh"
ASAN_GFX="$ROOT/tests/test_asan_gfx.sh"
CI="$ROOT/.github/workflows/ci.yml"
BIN="$ROOT/src/eigenscript"
ierr() { echo "renderer-required selftest: INSTRUMENT ERROR: $1"; exit 2; }

[ "$(uname -s)" = Linux ] || ierr "the missing-library plant is an ELF dynamic-loader property; run this on Linux"
command -v python3 >/dev/null 2>&1 || ierr "python3 missing"
python3 -c 'import yaml' 2>/dev/null || ierr "PyYAML missing (the ci.yml cases read the workflow with it)"
[ -x "$BIN" ] || ierr "build src/eigenscript first (make, or ./build.sh)"
W=$(mktemp -d "${TMPDIR:-/tmp}/eigs_1609.XXXXXX") || ierr "mktemp -d failed"
trap 'rm -rf "$W"' EXIT
BASH_BIN=$(command -v bash)

# ---- the plant ---------------------------------------------------------------
mkdir -p "$W/nosdl" || ierr "cannot create the plant directory"
: > "$W/nosdl/libSDL2-2.0.so.0"
: > "$W/nosdl/libSDL2.so"
HIDE="$W/nosdl${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

# Preflight, through the same launcher the sections use: the restored cases
# need a host whose SDL opens a dummy window, and the plant must really hide it.
# Neither is a skip: a case that cannot run is an instrument error.
. "$ROOT/tests/timeout_select.sh" || ierr "cannot source tests/timeout_select.sh"
eigs_timeout_select 60
. "$ROOT/tests/gfx_headless.sh" || ierr "cannot source tests/gfx_headless.sh"
printf 'print of (gfx_text_width of ["m", 1])\n' > "$W/gfxbuild.eigs"
case "$("$BIN" "$W/gfxbuild.eigs" 2>&1)" in
    *"undefined variable"*) ierr "src/eigenscript has no gfx builtins (not an EIGENSCRIPT_EXT_GFX build)" ;;
esac
printf 'o is gfx_open of [8, 8, "eigs #1609 preflight"]\nprint of f"sdl-present: {o}"\nignore is gfx_close of null\n' > "$W/probe.eigs"
out=$(gfx_headless_run 30 "$BIN" "$W/probe.eigs" 2>&1)
grep -qx 'sdl-present: true' <<< "$out" \
    || ierr "this host cannot open an SDL dummy window, so the restored-renderer cases cannot run here (install the SDL2 runtime, libsdl2-2.0-0 on Debian/Ubuntu; the dev image has it): $out"
out=$(LD_LIBRARY_PATH="$HIDE" gfx_headless_run 30 "$BIN" "$W/probe.eigs" 2>&1)
{ grep -qx 'sdl-present: false' <<< "$out" && grep -qx 'gfx_open: cannot load libSDL2' <<< "$out"; } \
    || ierr "the plant did not hide libSDL2 from gfx_open: $out"

# ---- ci.yml: the owner suite steps carry the switch -------------------------
# static_check CI [STRIP-JOB] -> "ok" or "bad: why". STRIP-JOB removes the
# switch from that job's suite step before checking (the planted copy).
static_check() {
    python3 - "$1" "${2:-}" <<'PY'
import sys, yaml
path, strip = sys.argv[1], sys.argv[2]
wf = yaml.safe_load(open(path))
jobs, wenv = wf.get("jobs") or {}, wf.get("env") or {}
OWNERS = ("build-and-test-linux", "sanitizers-core")
bad = []
for jid in OWNERS:
    j = jobs.get(jid)
    if not isinstance(j, dict):
        bad.append(f"{jid}: no such job"); continue
    steps = [s for s in j.get("steps") or [] if isinstance(s, dict) and "run_all_tests.sh" in str(s.get("run", ""))]
    if len(steps) != 1:
        bad.append(f"{jid}: {len(steps)} suite steps, want exactly 1"); continue
    if jid == strip:
        (steps[0].get("env") or {}).pop("EIGS_REQUIRE_GFX_RENDERER", None)
        (j.get("env") or {}).pop("EIGS_REQUIRE_GFX_RENDERER", None)
    env = {**wenv, **(j.get("env") or {}), **(steps[0].get("env") or {})}
    v = env.get("EIGS_REQUIRE_GFX_RENDERER")
    if str(v) != "1":
        bad.append(f"{jid}: its suite step runs with EIGS_REQUIRE_GFX_RENDERER={v!r}, want '1'")
print("bad: " + "; ".join(bad) if bad else "ok")
PY
}

# ---- the runner's own blocks --------------------------------------------------
# block LABEL -> the runner's [LABEL] block: from its `# [LABEL] ` comment
# header through the first column-0 `fi` after its `echo "[LABEL] ` header.
block() {
    awk -v L="$1" '
        index($0, "# [" L "] ") == 1 { on = 1; starts++ }
        on { print }
        on && index($0, "echo \"[" L "] ") == 1 { seen = 1 }
        on && seen && $0 == "fi" { on = 0; seen = 0 }
        END { if (starts != 1) exit 3 }
    ' "$RUNNER"
}
# fn NAME -> the runner's own definition of shell function NAME.
fn() {
    awk -v N="$1" '
        index($0, N "() {") == 1 { on = 1; n++ }
        on { print }
        on && $0 == "}" { on = 0 }
        END { if (n != 1) exit 3 }
    ' "$RUNNER"
}
for label in 132 133 137; do
    block "$label" > "$W/block$label.sh" || ierr "cannot find exactly one [$label] block in tests/run_all_tests.sh"
    grep -q "^echo \"\\[$label\\] " "$W/block$label.sh" || ierr "the [$label] block has no header line"
done
for f in section_skip rc_ok derive_count check check_program_status; do
    fn "$f" >> "$W/helpers.sh" || ierr "cannot find exactly one $f() in tests/run_all_tests.sh"
done
# [132]'s declared population, read from the block itself so the number lives
# in one place. A block that declares none fails the restored case below.
UC_WANT=$(sed -n 's/^    UC_WANT=\([1-9][0-9]*\)$/\1/p' "$W/block132.sh")
case "$UC_WANT" in *[!0-9]*|"") UC_WANT="" ;; esac

# The [137] child: test_asan_gfx.sh's own renderer probe, run as written.
mkdir -p "$W/t137" || ierr "cannot create the [137] child directory"
awk '/^# Say what the environment could not exercise/ { on = 1; n++ } on { print } END { if (n != 1) exit 3 }' \
    "$ASAN_GFX" > "$W/probe_tail.sh" || ierr "cannot find the renderer probe in tests/test_asan_gfx.sh"
grep -q 'ok "SDL2 real renderer opened under ASan"' "$W/probe_tail.sh" || ierr "the probe tail no longer reports an opened renderer"
{
    printf '#!/usr/bin/env bash\n'
    printf '# The ASan build, controls and corpus are left out: this child is the\n'
    printf '# renderer probe alone, so its PASS count starts at 0.\n'
    printf '. %q || exit 1\n' "$ROOT/tests/lsan_classify.sh"
    printf 'PASS=0; FAIL=0\n'
    printf 'ok()  { echo "  PASS: $1"; PASS=$((PASS+1)); }\n'
    printf 'bad() { echo "  FAIL: $1"; FAIL=$((FAIL+1)); }\n'
    printf 'TMO="timeout -k 5 60"\n'
    printf 'BIN=%q\n' "$BIN"
    printf 'unset DISPLAY WAYLAND_DISPLAY\n'
    printf 'export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy\n'
    cat "$W/probe_tail.sh"
} > "$W/t137/test_asan_gfx.sh"

# The harness: the runner's helpers, its counters, one block, then the counts.
cat > "$W/harness.sh" <<'EOF'
REAL_TESTS=$1; TESTS_DIR=$2; BLOCK=$3; FNS=$4; LABEL=$5
export EIGS_TEST_DIR="$REAL_TESTS"
. "$REAL_TESTS/suite_program_env.sh" || exit 2
. "$REAL_TESTS/gfx_headless.sh" || exit 2
. "$REAL_TESTS/timeout_select.sh" || exit 2
. "$REAL_TESTS/lsan_classify.sh" || exit 2
. "$REAL_TESTS/golden_lib.sh" || exit 2
. "$REAL_TESTS/../tools/child_plan.sh" || exit 2
eigs_timeout_select 180
TOTAL=0; PASS=0; FAIL=0; SKIPPED=0; LEAKED=0
TOLERATED_LSAN_REPORTS=$(mktemp "${TMPDIR:-/tmp}/eigs_1609_lsan.XXXXXX") || exit 2
. "$FNS/helpers.sh" || exit 2
unset EIGS_GFX137_DEFER GOLDEN_VARIANT EIGS_GOLDEN_BLESS_DIR EIGS_GOLDEN_BLESS_LABEL
# The runner's echo seam records the section label; golden_begin keys on it.
__EIGS_SEC_LABEL="[$LABEL]"
. "$BLOCK"
rm -f "$TOLERATED_LSAN_REPORTS"
echo "COUNTS total=$TOTAL pass=$PASS fail=$FAIL skipped=$SKIPPED"
EOF

# ---- cases -------------------------------------------------------------------
n=0 fail=0
ok()  { n=$((n + 1)); echo "  PASS: $1"; }
bad() { n=$((n + 1)); fail=$((fail + 1)); echo "  FAIL: $1"; printf '%s\n' "${2:-}" | tail -25 | sed 's/^/      /'; }

# run_block LABEL REQUIRE(1|"") HIDE(1|"") [NAME=VALUE...] -> the block's
# output in $OUT; any NAME=VALUE is added to the block's environment.
run_block() {
    local label=$1 req=$2 hide=$3 tdir="$ROOT/tests" envs=(env -u EIGS_REQUIRE_GFX_RENDERER)
    shift 3
    [ "$label" = 137 ] && tdir="$W/t137"
    [ -n "$req" ] && envs+=(EIGS_REQUIRE_GFX_RENDERER=1)
    [ -n "$hide" ] && envs+=("LD_LIBRARY_PATH=$HIDE")
    envs+=("$@")
    OUT=$(cd "$ROOT/src" && "${envs[@]}" \
          "$BASH_BIN" "$W/harness.sh" "$ROOT/tests" "$tdir" "$W/block$label.sh" "$W" "$label" 2>&1)
    [ "$label" = 133 ] && compared133
    return 0
}
# compared133: the golden files this [133] run matched, added to $W/compared133.
compared133() {
    awk 'index($0, "  PASS: [133] stdout matches tests/golden/") == 1 || index($0, "  PASS: [133] stderr matches tests/golden/") == 1 {
             sub(/^.* matches tests[/]golden[/]/, ""); print }' <<< "$OUT" >> "$W/compared133"
}
counts() { sed -n 's/^COUNTS //p' <<< "$OUT"; }
has()   { grep -q -- "$1" <<< "$OUT"; }
hasx()  { grep -qxF -- "$1" <<< "$OUT"; }
# The red verdict: one FAIL, nothing passed or skipped, and the FAIL names the
# switch and the loader's own reason.
red_ok() {
    [ "$(counts)" = "total=1 pass=0 fail=1 skipped=0" ] \
        && grep -E '^  FAIL: ' <<< "$OUT" | grep -F 'EIGS_REQUIRE_GFX_RENDERER=1' | grep -qF 'cannot load libSDL2'
}

# Exercise the owner lane from its entry point, including the runner preamble.
# The section planner also selects [137]; use the linux / clang lane's normal
# deferral of that duplicate ASan corpus to linux / gcc.
OUT=$(env -u EIGS_SUITE_SHARD -u EIGS_SUITE_CHANGED -u EIGS_PLAN_ACTIVE -u EIGS_PLAN_TESTS_DIR \
      EIGS_SUITE_SECTIONS='132 133' EIGS_REQUIRE_GFX_RENDERER=1 EIGS_GFX137_DEFER=linux-clang \
      LD_LIBRARY_PATH="$HIDE" "$BASH_BIN" "$RUNNER" 2>&1)
runner_rc=$?
if [ "$runner_rc" -eq 1 ] \
   && has '^  FAIL: \[132\] .*EIGS_REQUIRE_GFX_RENDERER=1.*cannot load libSDL2' \
   && has '^  FAIL: \[133\] .*EIGS_REQUIRE_GFX_RENDERER=1.*cannot load libSDL2'; then
    ok "real runner: [132] and [133] fail when the lane requires the hidden renderer"
else
    bad "real runner: want exit 1 and a required-renderer failure in both [132] and [133], got exit $runner_rc" "$OUT"
fi

# [132]
run_block 132 1 1
if red_ok; then ok "[132] required, SDL hidden: FAIL names the switch and 'cannot load libSDL2'"
else bad "[132] required, SDL hidden: want one FAIL naming EIGS_REQUIRE_GFX_RENDERER=1 and the loader reason" "$OUT"; fi
run_block 132 1 ""
if [ -n "$UC_WANT" ] && [ "$(counts)" = "total=$UC_WANT pass=$UC_WANT fail=0 skipped=0" ] \
   && hasx "  PASS: real-pixel containment + overlay z-order + planted faults ($UC_WANT checks)"; then
    ok "[132] required, SDL restored: the $UC_WANT declared real-pixel checks pass"
else bad "[132] required, SDL restored: want the block's declared UC_WANT=${UC_WANT:-<none>} checks passing" "$OUT"; fi
run_block 132 "" 1
if [ "$(counts)" = "total=0 pass=0 fail=0 skipped=1" ] && hasx '  SKIP: gfx_open failed (no SDL2)'; then
    ok "[132] not required, SDL hidden: still a counted capability skip"
else bad "[132] not required, SDL hidden: want the counted skip" "$OUT"; fi

# [133], a golden transcript (#1298): green_ok KEY -> every row passed, and
# both streams matched the goldens of that availability key.
green_ok() {
    local c total
    c=$(counts); total=${c#total=}; total=${total%% *}
    [ -n "$total" ] && [ "$total" -gt 2 ] && [ "$c" = "total=$total pass=$total fail=0 skipped=0" ] \
        && has "^  PASS: \[133\] stdout matches tests/golden/133\.$1\.stdout$" \
        && has "^  PASS: \[133\] stderr matches tests/golden/133\.$1\.stderr$"
}
run_block 133 "" 1
NOREQ_OUT=$OUT NOREQ_COUNTS=$(counts)
run_block 133 1 1
NT=${NOREQ_COUNTS#total=}; NT=${NT%% *}
if [ -n "$NT" ] && [ "$NOREQ_COUNTS" = "total=$NT pass=$NT fail=0 skipped=0" ] \
   && [ "$(counts)" = "total=$((NT + 1)) pass=$NT fail=1 skipped=0" ] \
   && [ "$(grep -c '^  FAIL: ' <<< "$OUT")" = 1 ] \
   && grep -E '^  FAIL: ' <<< "$OUT" | grep -F 'EIGS_REQUIRE_GFX_RENDERER=1' | grep -qF 'cannot load libSDL2' \
   && [ "$(grep -E '^  (PASS|FAIL|SKIP):' <<< "$OUT" | grep -v '^  FAIL: ')" = "$(grep -E '^  (PASS|FAIL|SKIP):' <<< "$NOREQ_OUT")" ]; then
    ok "[133] required, SDL hidden: the switch adds exactly one row, a FAIL naming it and 'cannot load libSDL2'"
else bad "[133] required, SDL hidden: want the not-required rows ($NOREQ_COUNTS) plus one FAIL naming EIGS_REQUIRE_GFX_RENDERER=1 and the loader reason" "$OUT"; fi
run_block 133 1 ""
if green_ok 'gfx1[01]' \
   && has '^  PASS: the pixel proof ran on a real SDL renderer in all three passes' \
   && ! has 'NOTE: dummy SDL unavailable'; then
    ok "[133] required, SDL restored: the pixel proof runs in all three passes"
else bad "[133] required, SDL restored: want every row passing, a renderer golden, and the pixel proof in every pass" "$OUT"; fi
OUT=$NOREQ_OUT
if green_ok gfx-nosdl && has 'NOTE: dummy SDL unavailable' \
   && ! has 'pixel proof ran on a real SDL renderer'; then
    ok "[133] not required, SDL hidden: still green on the gfx-nosdl goldens, with its no-renderer NOTE"
else bad "[133] not required, SDL hidden: want every row passing on the gfx-nosdl goldens + the NOTE" "$OUT"; fi
# SDL loads and draws, but its dummy audio driver has no device of this name,
# so audio_open answers 0 with no diagnostic (src/ext_gfx.c): a host whose SDL
# renders and opens no audio device.
run_block 133 "" "" SDL_AUDIO_DEVICE_NAME=eigs-1298-no-such-device
if green_ok gfx10 && has '^  PASS: the pixel proof ran on a real SDL renderer in all three passes' \
   && has 'NOTE: no audio device' && ! has 'NOTE: dummy SDL unavailable'; then
    ok "[133] not required, audio device refused: green on the gfx10 goldens, with its no-audio NOTE"
else bad "[133] not required, audio device refused: want every row passing on the gfx10 goldens + the pixel proof + the no-audio NOTE" "$OUT"; fi
# gfx_headless_run sets SDL_VIDEODRIVER=dummy before invoking timeout.
# Select a nonexistent driver at that final boundary so the real SDL_Init
# fails with a recognizable diagnostic. Keep the real timeout and runtime.
mkdir "$W/refuse-video" || ierr "cannot create the driver-plant directory"
timeout_path=$(command -v "${EIGS_TMO%% *}") || ierr "cannot locate the timeout launcher"
cat > "$W/refuse-video/timeout" <<'PLANT'
#!/usr/bin/env bash
export SDL_VIDEODRIVER=eigs-2679-missing-driver
exec "$REAL_TIMEOUT" "$@"
PLANT
chmod +x "$W/refuse-video/timeout" || ierr "cannot make the driver plant executable"
run_block 133 "" "" "PATH=$W/refuse-video:$PATH" "REAL_TIMEOUT=$timeout_path" "TMPDIR=$W"
if has '^COUNTS .* fail=[1-9][0-9]* skipped=0$' \
   && has '^  FAIL: .*\[133\] gfx availability 0[01] .*gfx_open: SDL_Init failed: .*eigs-2679-missing-driver' \
   && ! has '--bless 133'; then
    ok "[133] SDL_Init failure names the availability bits and the driver's diagnostic, without offering a bless"
else bad "[133] SDL_Init failure: want the gfx FAIL to quote the planted driver and no --bless 133 hint" "$OUT"; fi

# Every golden file of [133] was compared by one of the runs above.
declared=$(cd "$ROOT/tests/golden" && for f in 133.*; do [ -f "$f" ] && echo "$f"; done | LC_ALL=C sort)
compared=$(LC_ALL=C sort -u "$W/compared133")
if [ -n "$declared" ] && [ "$declared" = "$compared" ]; then
    ok "[133]: each of its $(wc -l <<< "$declared" | tr -d ' ') golden files was compared by a case"
else bad "[133]: its golden files and the files the cases compared differ (< golden only, > compared only)" \
         "$(diff <(printf '%s\n' "$declared") <(printf '%s\n' "$compared") | grep '^[<>]')"; fi

# [137]
run_block 137 1 1
if red_ok && ! hasx '  GFX137: ran'; then
    ok "[137] required, SDL hidden: FAIL names the switch and 'cannot load libSDL2'; no owner receipt"
else bad "[137] required, SDL hidden: want one FAIL naming the switch and the reason, and no GFX137 receipt" "$OUT"; fi
run_block 137 1 ""
if [ "$(counts)" = "total=1 pass=1 fail=0 skipped=0" ] && hasx '  GFX137: ran' \
   && hasx '  PASS: SDL2 real renderer opened under ASan'; then
    ok "[137] required, SDL restored: PASS relays the opened-renderer line and the receipt"
else bad "[137] required, SDL restored: want PASS, the relayed renderer line and the receipt" "$OUT"; fi
run_block 137 "" 1
if [ "$(counts)" = "total=1 pass=1 fail=0 skipped=0" ] && hasx '  GFX137: ran' \
   && has 'NOTE: no SDL2 renderer coverage'; then
    ok "[137] not required, SDL hidden: still a PASS with its no-renderer NOTE"
else bad "[137] not required, SDL hidden: want PASS + the NOTE" "$OUT"; fi

# ci.yml
res=$(static_check "$CI")
if [ "$res" = ok ]; then ok "ci.yml: the linux and asan-shard suite steps set EIGS_REQUIRE_GFX_RENDERER=1"
else bad "ci.yml: an owner suite step does not require the renderer" "$res"; fi
res=$(static_check "$CI" sanitizers-core)
case "$res" in
    "bad: sanitizers-core:"*) ok "ci.yml plant: the asan shards' switch removed is caught" ;;
    *) bad "ci.yml plant: the asan shards' switch removed is NOT caught" "$res" ;;
esac

[ "$n" -eq 15 ] || { echo "renderer-required selftest: ran $n cases, want 15"; exit 1; }
echo "PLAN: $n"
echo "renderer-required selftest: $((n - fail)) of $n passed"
[ "$fail" -eq 0 ]
