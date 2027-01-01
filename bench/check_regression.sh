#!/bin/bash
# Deterministic perf regression gate (#398). Wall-clock medians flake on shared
# CI runners, so the GATE uses cachegrind instruction counts (Ir) instead:
# same binary + same input in one environment gives a diffable instruction
# count; glibc ifunc selection can vary across hosts (#1939). The --vs
# verdict uses declared max_ci bounds or the undeclared CI threshold;
# checked-in files use FILE_THRESHOLD_PCT.
#
#   bench/check_regression.sh            # gate: compare vs bench/baseline.txt
#   bench/check_regression.sh --update   # regenerate the baseline
#   bench/check_regression.sh --selftest # prove a 2x-work pessimization is caught
#   bench/check_regression.sh --vs BASE NAMED # compare using base and named reference builds
#   bench/check_regression.sh --list-vs  # derived --vs workload/tier population
set -u
DIR="$(cd "$(dirname "$0")" && pwd)"
EIGS="${EIGENSCRIPT:-$DIR/../src/eigenscript}"
BASELINE="${BASELINE_OVERRIDE:-$DIR/baseline.txt}"
VALGRIND="${VALGRIND:-valgrind}"
FILE_THRESHOLD_PCT=5
FILE_THRESHOLD_PERMILLE=$(( FILE_THRESHOLD_PCT * 10 ))
# Printed deltas carry 3 decimals; the declaration and file-mode verdicts
# retain their exact arithmetic.
pct() { awk -v a="$1" -v b="$2" 'BEGIN { printf "%.3f", (a - b) * 100 / b }'; }

# Drop caller EIGS_* settings, then select the requested tier explicitly.
# --vs measures every codspeed.yml workload in both tiers
# (tools/phase2_cost.sh --population), so its own CI log can re-declare every max_ci (#1939).
ir_of() {  # ir_of <binary> <file> [jit|off] -> instruction count
    local tier="${3:-jit}" tier_env=
    case "$tier" in jit) ;; off) tier_env=EIGS_JIT_OFF=1 ;; *) return 2 ;; esac
    # Capture the producer before parsing it.  This is the standard portable
    # shell pattern when a pipeline must preserve an earlier command's status
    # (rather than relying on the pipeline's final command or bash pipefail).
    out=$(mktemp) || return
    # Measure in a fixed environment. Since 0.49 each process draws a
    # random SipHash key (#3179), and the count also rises about 800 Ir per
    # environment variable, so the caller's shell would move every row.
    # Start empty, pin the key, and pass through only the self-test's own
    # stand-in variables (set only by --selftest), from the repository
    # root (the working directory moves a count too). Builds before 0.49
    # ignore EIGS_HASH_KEY. The spelling of the binary path still moves a
    # count by up to a few hundred Ir (about 0.001%).
    local vg pass=()
    vg=$(command -v "$VALGRIND") || vg=$VALGRIND
    case "$vg" in /*) ;; *) vg="$PWD/$vg" ;; esac
    for v in $(compgen -e | grep -E '^(BENCH_SELFTEST_[A-Z_]+|MEASURE_LOG)$'); do
        pass+=("$v=${!v}")
    done
    local bin=$1 file=$2
    case "$bin" in /*) ;; *) bin="$PWD/$bin" ;; esac
    case "$file" in /*) ;; *) file="$PWD/$file" ;; esac
    (cd "$DIR/.." && env -i PATH=/usr/local/bin:/usr/bin:/bin ${pass[@]+"${pass[@]}"} $tier_env \
        EIGS_HASH_KEY=0123456789abcdef0123456789abcdef \
        "$vg" --tool=cachegrind --cachegrind-out-file=/dev/null "$bin" "$file") >"$out" 2>&1
    status=$?
    if [ "$status" -ne 0 ]; then
        cat "$out" >&2
        rm -f "$out"
        return "$status"
    fi
    count=$(grep -oE "I *refs:[ ]*[0-9,]+" "$out" | grep -oE "[0-9,]+" | tr -d ',')
    parse_status=$?
    rm -f "$out"
    if [ "$parse_status" -ne 0 ] || ! [[ "$count" =~ ^[0-9]+$ ]] || [ "$count" -le 0 ]; then
        echo "invalid cachegrind I refs summary" >&2
        return 1
    fi
    printf '%s\n' "$count"
}

case "${1:-}" in
--update)
    next=$(mktemp "$BASELINE.XXXXXX") || exit 1
    trap 'rm -f "$next"' EXIT
    for f in "$DIR"/*.eigs; do
        count=$(ir_of "$EIGS" "$f") || exit $?
        echo "$(basename "$f" .eigs) $count" >> "$next" || exit 1
    done
    mv "$next" "$BASELINE" || exit 1
    echo "baseline updated:"; cat "$BASELINE"; exit 0 ;;
--selftest)
    base=$(ir_of "$EIGS" "$DIR/scalar_loop.eigs") || exit $?
    tmp=$(mktemp --suffix=.eigs)
    # ~2x the iterations of scalar_loop => ~2x instructions, well over threshold.
    printf 'total is 0\nfor i in range of 80000:\n    total is total + (i * 2) - 1\nprint of total\n' > "$tmp"
    doubled=$(ir_of "$EIGS" "$tmp") || { status=$?; rm -f "$tmp"; exit "$status"; }; rm -f "$tmp"
    inc=$(pct "$doubled" "$base")
    diagnostic=$(mktemp)
    python3 "$DIR/../tools/phase2_cost_declarations.py" \
        --row bench/scalar_loop.eigs jit "$base" "$doubled" >"$diagnostic" 2>&1
    status=$?
    if [ "$status" -eq 1 ] && grep -q '^  REGRESSION:' "$diagnostic"; then
        echo "SELFTEST OK: a 2x-work pessimization is flagged by max_ci (+${inc}% Ir)"
    else
        cat "$diagnostic"; rm -f "$diagnostic"
        echo "SELFTEST FAILED: 2x pessimization not flagged by max_ci (+${inc}%) — gate is vacuous"; exit 1
    fi
    rm -f "$diagnostic"
    # Second plant, the stale direction: a baseline 2x ABOVE the real count
    # must make the default gate fail, not print ok (the decay the two-sided
    # check exists to stop).
    fake=$(mktemp) || exit 1
    diagnostic=$(mktemp) || exit 1
    trap 'rm -f "$fake" "$diagnostic"' EXIT
    expect_failure() {
        if BASELINE_OVERRIDE="$fake" bash "$0" >"$diagnostic" 2>&1 ||
           ! grep -Fq "$1" "$diagnostic"; then
            cat "$diagnostic"
            echo "SELFTEST FAILED: expected $1"; exit 1
        fi
        echo "SELFTEST OK: $1"
    }
    awk '$1 != "scalar_loop"' "$BASELINE" > "$fake"
    expect_failure 'missing baseline: scalar_loop'
    cp "$BASELINE" "$fake"
    echo "removed_workload 1" >> "$fake"
    expect_failure 'missing workload: removed_workload'
    awk -v n="$((base * 2))" '$1 == "scalar_loop" {$2=n} {print}' "$BASELINE" > "$fake"
    expect_failure 'STALE BASELINE: scalar_loop'
    rm -f "$fake" "$diagnostic"
    trap - EXIT

    # A real runtime error still leaves cachegrind's positive summary behind.
    # The profiler's nonzero status, not that superficially valid count, must
    # decide the gate result.
    bad=$(mktemp --suffix=.eigs)
    plant=$(mktemp)
    # R22-2: division by zero is IEEE, so use the same DIV expression with
    # a string operand to keep this a real runtime failure in every mode.
    printf 'print of (1 / "bad")\n' > "$bad"
    printf '#!/bin/sh\n"%s" "%s"\nstatus=$?\necho "I refs: 1,000" >&2\nexit "$status"\n' "$EIGS" "$bad" > "$plant"
    chmod +x "$plant"
    diagnostic=$(mktemp)
    if ir_of "$plant" "$DIR/scalar_loop.eigs" >/dev/null 2>"$diagnostic"; then
        rm -f "$bad" "$plant" "$diagnostic"
        echo "SELFTEST FAILED: nonzero runtime with a positive Ir summary passed"; exit 1
    fi
    if ! grep -qE 'I *refs:[ ]*[1-9][0-9,]*' "$diagnostic"; then
        rm -f "$bad" "$plant" "$diagnostic"
        echo "SELFTEST FAILED: runtime failure plant emitted no positive Ir summary"; exit 1
    fi
    rm -f "$bad" "$plant" "$diagnostic"
    echo "SELFTEST OK: nonzero runtime with a positive Ir summary is rejected"

    # The --vs cases run in a scratch checkout against a ledger written there, so no case depends on
    # what tests/phase2/cost_expect.txt declares today (its rows leave one by one; it is empty at a release).
    scratch=$(mktemp -d) || exit 1
    measure_log="$scratch/measure.log"
    profiler="$scratch/valgrind"
    profiler_source="$scratch/valgrind.py"
    current="$scratch/current"
    reference="$scratch/reference"
    named_reference="$scratch/named-reference"
    printf '#!/bin/sh\nexit 0\n' > "$current"
    cp "$current" "$reference"
    cp "$current" "$named_reference"
    # The stand-in profiler changes one count tuple. The target is chosen from
    # the derived population below rather than hard-coded in this fixture.
    cat > "$profiler_source" <<'EOF'
import os
from pathlib import Path
import sys

root = Path(os.environ['BENCH_SELFTEST_ROOT']).resolve()
if os.environ.get('EIGS_HASH_KEY') != '0123456789abcdef' * 2:
    raise SystemExit('ir_of did not pin EIGS_HASH_KEY')
if 'IR_CALLER_PROBE' in os.environ:
    raise SystemExit('ir_of inherited the caller environment')
if Path.cwd() != root:
    raise SystemExit('ir_of ran outside the repository root')
binary, file = map(Path, sys.argv[-2:])
tier = 'off' if os.environ.get('EIGS_JIT_OFF') == '1' else 'jit'
row = file.resolve().relative_to(root).as_posix() + '\t' + tier
with open(os.environ['MEASURE_LOG'], 'a') as log:
    log.write(f'{binary.name}\t{row}\n')
plant = os.environ.get('BENCH_SELFTEST_PLANT', '')
# (current, reference = the base, named-reference); declared rows have max_ci 0.3.
counts = {
    'declared-over': (1013000, 1000000, 1000000),        # +1.3% > 0.3
    'declared-stale': (990000, 1000000, 1000000),        # -1.0% < 0.3 - 0.5
    'deleted-declaration': (1060000, 1060000, 1000000),  # base holds the candidate's tree: +6% vs named only
    'undeclared-base-fail': (2000000, 1000000, 2000000),
    'undeclared-pass': (1000000, 1000000, 960000),
    'undeclared-named-fail': (1300000, 1300000, 1000000),
}.get(plant)
target = os.environ['BENCH_SELFTEST_' + ('UNDECLARED' if plant.startswith('undeclared') else 'DECLARED')]
count = 1000000
if counts and row == target:
    count = counts[('current', 'reference', 'named-reference').index(binary.name)]
print(f'I refs: {count}')
EOF
    python_executable=$(python3 -c 'import sys; print(sys.executable)') || exit 1
    printf '#!/bin/sh\nexec "%s" "%s" "$@"\n' "$python_executable" "$profiler_source" > "$profiler"
    chmod +x "$profiler" "$current" "$reference" "$named_reference"
    # --list-vs reads both the index (git ls-files) and working files. Copy
    # them separately so an untracked workload never becomes a tracked one.
    # Import existing object IDs without writing blobs to the shared store.
    mirror_tree() {
        local src=$1 dst=$2 changed
        git -C "$src" ls-files --stage -z > "$scratch/index" || return 1
        git -C "$src" diff --no-renames --name-only -z HEAD > "$scratch/overlay" || return 1
        git -C "$src" ls-files -o --exclude-standard -z >> "$scratch/overlay" || return 1
        # A hook may export its own index. Never aim scratch writes at it.
        unset GIT_INDEX_FILE GIT_DIR GIT_WORK_TREE GIT_COMMON_DIR
        git -C "$src" worktree add --quiet --detach "$dst" HEAD || return 1
        git -C "$dst" read-tree --empty || return 1
        git -C "$dst" update-index -z --index-info < "$scratch/index" || return 1
        while IFS= read -r -d '' changed; do
            rm -f "$dst/$changed" || return 1
            if [ -e "$src/$changed" ] || [ -L "$src/$changed" ]; then
                mkdir -p "$dst/$(dirname "$changed")" && cp -pP "$src/$changed" "$dst/$changed" || return 1
            fi
        done < "$scratch/overlay"
    }

    st="$scratch/selftest-tree"
    trap 'git -C "$DIR/.." worktree remove --force "$st" >/dev/null 2>&1; rm -rf "$scratch"' EXIT
    mirror_tree "$DIR/.." "$st" || exit 1
    # Exercise that same copy on three private repositories. Each case
    # changes the workload set relative to HEAD or leaves a file untracked.
    for change in added removed untracked; do
        (
            set -e
            src="$scratch/$change-src"
            dst="$scratch/$change-dst"
            git init -q "$src"
            mkdir -p "$src/bench" "$src/tests/phase2" "$src/tools"
            cp "$DIR/check_regression.sh" "$src/bench/"
            cp "$DIR/../tools/phase2_cost.sh" "$DIR/../tools/phase2_cost_declarations.py" "$src/tools/"
            : > "$src/tests/phase2/cost_expect.txt"
            : > "$src/bench/control.eigs"
            echo 'exec: ./src/eigenscript bench/control.eigs' > "$src/codspeed.yml"
            if [ "$change" = removed ]; then : > "$src/bench/probe.eigs"; fi
            git -C "$src" add bench tools tests codspeed.yml
            git -C "$src" -c user.name=bench -c user.email=bench@example.org commit -qm fixture --no-gpg-sign
            case "$change" in
                added)
                    : > "$src/bench/probe.eigs"
                    git -C "$src" add bench/probe.eigs
                    echo 'exec: ./src/eigenscript bench/probe.eigs' >> "$src/codspeed.yml" ;;
                removed) git -C "$src" rm -q bench/probe.eigs ;;
                untracked) : > "$src/bench/probe.eigs" ;;
            esac
            "$src/bench/check_regression.sh" --list-vs > "$scratch/source-rows"
            mirror_tree "$src" "$dst"
            "$dst/bench/check_regression.sh" --list-vs > "$scratch/mirror-rows"
            cmp "$scratch/source-rows" "$scratch/mirror-rows"
            git -C "$dst" ls-files --stage -z > "$scratch/mirror-index"
            cmp "$scratch/index" "$scratch/mirror-index"
            if [ "$change" = removed ]; then
                test ! -e "$dst/bench/probe.eigs"
            else
                cmp "$src/bench/probe.eigs" "$dst/bench/probe.eigs"
            fi
        )
        if [ "$?" -ne 0 ]; then
            echo "SELFTEST FAILED: scratch population for $change workload"; exit 1
        fi
        echo "SELFTEST OK: scratch population agrees with --list-vs for $change workload"
    done
    gate="$st/bench/check_regression.sh"
    ledger="$st/tests/phase2/cost_expect.txt"
    "$gate" --list-vs > "$scratch/population" || exit $?
    # The population's size, derived apart from the gate's own derivation: every tracked workload, two tiers.
    want_rows=$(( 2 * $(git -C "$st" ls-files ':(glob)bench/*.eigs' ':(glob)tests/bench_*.eigs' | wc -l) ))
    [ "$want_rows" -ge 4 ] \
        || { echo "SELFTEST FAILED: need at least two workloads (four rows), got $want_rows rows"; exit 1; }
    [ "$(wc -l < "$scratch/population")" -eq "$want_rows" ] \
        || { echo "SELFTEST FAILED: --list-vs printed $(wc -l < "$scratch/population") rows, tracked workloads give $want_rows"; exit 1; }
    # The second row has no declaration. All other rows use max_ci 0.3.
    export BENCH_SELFTEST_DECLARED BENCH_SELFTEST_UNDECLARED
    BENCH_SELFTEST_DECLARED=$(sed -n 1p "$scratch/population"); BENCH_SELFTEST_UNDECLARED=$(sed -n 2p "$scratch/population")
    write_ledger() { # the rows (workload TAB tier) that get no declaration
        awk -v a="$1" -v b="${2:-}" '$0 != a && $0 != b {
            print $0 "\t0.3\tR5\tbench self-test declaration" }' \
            "$scratch/population" > "$ledger"
    }
    write_ledger "$BENCH_SELFTEST_UNDECLARED" || exit 1
    bash "$st/tools/phase2_cost.sh" --declared all > "$scratch/declared" || exit 1
    want_decl=$(awk 'NF {n++} END {print n+0}' "$scratch/declared") || exit 1
    [ "$want_decl" -eq $(( want_rows - 1 )) ] || { echo "SELFTEST FAILED: the written ledger gives $want_decl declarations for $want_rows rows"; exit 1; }
    # Keep the probe outside the BENCH_SELFTEST_* allowlist so the profiler can detect a missing env -i.
    if ! IR_CALLER_PROBE=1 BENCH_SELFTEST_ROOT="$st" MEASURE_LOG="$measure_log" \
      VALGRIND="$profiler" EIGENSCRIPT="$current" "$gate" --vs "$reference" "$named_reference" >"$scratch/population.out" 2>&1; then
        cat "$scratch/population.out"
        echo "SELFTEST FAILED: valid derived benchmark population was rejected"; exit 1
    fi
    if ! grep -Fxq "no instruction-count regressions vs reference (declared max_ci; undeclared CI threshold; declared rows applied=${want_decl}; measured rows=${want_rows})" "$scratch/population.out"; then
        cat "$scratch/population.out"
        echo "SELFTEST FAILED: clean control did not print declared rows applied=${want_decl}; measured rows=${want_rows}"; exit 1
    fi
    sed -n '/^no instruction-count regressions vs reference /p' "$scratch/population.out"
    echo "SELFTEST OK: a base that holds the candidate's tree passes (declared rows applied=${want_decl}; measured rows=${want_rows})"
    # Expected measurements: every row on the candidate and the named reference, the base only for
    # rows with no declaration. Both lists come from the population and the row the ledger leaves undeclared.
    while IFS= read -r row; do
        printf 'current\t%s\nnamed-reference\t%s\n' "$row" "$row"
        [ "$row" != "$BENCH_SELFTEST_UNDECLARED" ] || printf 'reference\t%s\n' "$row"
    done < "$scratch/population" | sort > "$scratch/expected"
    if ! sort "$measure_log" | cmp -s - "$scratch/expected"; then
        echo "SELFTEST FAILED: a workload/tier was skipped or measured more than once"; exit 1
    fi
    echo "SELFTEST OK: every derived workload/tier is measured once"
    BENCH_SELFTEST_ROOT="$st" MEASURE_LOG="$measure_log" VALGRIND="$profiler" EIGENSCRIPT="$current" \
      "$gate" --vs "$reference" >"$scratch/one-binary.out" 2>&1
    got_rc=$?
    if [ "$got_rc" -ne 2 ] || ! grep -q 'requires base and named-reference binaries' "$scratch/one-binary.out"; then
        cat "$scratch/one-binary.out"
        echo "SELFTEST FAILED: --vs with one binary was not refused (rc=$got_rc)"; exit 1
    fi
    echo "SELFTEST OK: --vs with one binary is refused (no named reference)"
    run_plant() { # environment value, expected verdict, row (workload TAB tier), expected rc
        plant_name=$1 verdict=$2 row=$3 want_rc=$4
        BENCH_SELFTEST_PLANT="$plant_name" BENCH_SELFTEST_ROOT="$st" \
          MEASURE_LOG="$measure_log" VALGRIND="$profiler" EIGENSCRIPT="$current" \
          "$gate" --vs "$reference" "$named_reference" >"$scratch/$plant_name.out" 2>&1
        got_rc=$?
        if [ "$got_rc" -ne "$want_rc" ] || ! grep -qF "$verdict: ${row%$'\t'*} tier=${row#*$'\t'} " "$scratch/$plant_name.out"; then
            cat "$scratch/$plant_name.out"
            echo "SELFTEST FAILED: $plant_name did not produce $verdict for ${row/$'\t'/ } (rc=$got_rc)"; exit 1
        fi
        echo "SELFTEST OK: $plant_name produces $verdict for ${row/$'\t'/ }"
    }
    run_plant declared-over REGRESSION "$BENCH_SELFTEST_DECLARED" 1
    run_plant declared-stale 'STALE DECLARATION' "$BENCH_SELFTEST_DECLARED" 1
    run_plant undeclared-base-fail REGRESSION "$BENCH_SELFTEST_UNDECLARED" 1
    run_plant undeclared-pass ok "$BENCH_SELFTEST_UNDECLARED" 0
    run_plant undeclared-named-fail REGRESSION "$BENCH_SELFTEST_UNDECLARED" 1
    # A declaration deleted without its cost being recovered: the base equals the candidate, so only
    # the named reference can reject the row.
    write_ledger "$BENCH_SELFTEST_UNDECLARED" "$BENCH_SELFTEST_DECLARED" || exit 1
    run_plant deleted-declaration REGRESSION "$BENCH_SELFTEST_DECLARED" 1
    git -C "$DIR/.." worktree remove --force "$st" || exit 1
    trap - EXIT
    rm -rf "$scratch"
    exit 0 ;;
--vs|--list-vs)
    # Base and candidate use this gate's own measurement recipe. Its CI
    # counts, including off-tier declarations, are the source of max_ci.
    ref="${2:-}"; named="${3:-}"; fail=0; used=0; named_rows=0; base_rows=0
    if [ "$1" = --vs ] && { [ -z "$ref" ] || [ -z "$named" ]; }; then
        echo "  FAIL: --vs requires base and named-reference binaries"; exit 2
    fi
    decl=$(bash "$DIR/../tools/phase2_cost.sh" --declared all) \
        || { echo "  FAIL: cannot read the declared costs (tools/phase2_cost.sh --declared all)"; exit 2; }
    ndecl=$(awk 'NF {n++} END {print n+0}' <<< "$decl")
    work=$(mktemp -d "${TMPDIR:-/tmp}/eigs-bench-vs.XXXXXX") || exit 2
    trap 'rm -rf "$work"' EXIT
    bash "$DIR/../tools/phase2_cost.sh" --population > "$work/population" \
        || { echo "  FAIL: cannot derive the CodSpeed population"; exit 2; }
    if [ "$1" = --list-vs ]; then cat "$work/population"; exit 0; fi
    nrows=$(wc -l < "$work/population")
    echo "  tiers: explicit jit/off (caller EIGS_* unset); column: max_ci; stale_below_max=0.5; declared rows: $ndecl; measured rows: $nrows"
    while IFS=$'\t' read -r workload tier; do
        f="$DIR/../$workload"
        [ -f "$f" ] || { echo "  FAIL: missing workload: $workload"; exit 2; }
        a=$(ir_of "$EIGS" "$f" "$tier") || exit $?
        row=$(awk -F'\t' -v w="$workload" -v t="$tier" '$1 == w && $2 == t' <<< "$decl")
        n=$(ir_of "$named" "$f" "$tier") || exit $?
        [[ "$a" =~ ^[1-9][0-9]*$ && "$n" =~ ^[1-9][0-9]*$ ]] \
            || { echo "  FAIL: $workload $tier: no instruction count (cand='$a' named='$n')"; exit 2; }
        if [ -n "$row" ]; then used=$((used + 1)); else
            b=$(ir_of "$ref" "$f" "$tier") || exit $?
            [[ "$b" =~ ^[1-9][0-9]*$ ]] || { echo "  FAIL: $workload $tier: no base instruction count"; exit 2; }
            python3 "$DIR/../tools/phase2_cost_declarations.py" \
                --row "$workload" "$tier" "$b" "$a"
            rc=$?; [ "$rc" -le 1 ] || exit "$rc"; [ "$rc" -eq 0 ] || fail=1
            base_rows=$((base_rows + 1))
        fi
        # Declared rows use the named pre-number-model build; undeclared rows
        # must pass both that comparison and the candidate-base comparison.
        python3 "$DIR/../tools/phase2_cost_declarations.py" \
            --row "$workload" "$tier" "$n" "$a"
        rc=$?
        named_rows=$((named_rows + 1))
        [ "$rc" -le 1 ] || exit "$rc"
        [ "$rc" -eq 0 ] || fail=1
    done < "$work/population"
    # Every declaration was measured exactly once, regardless of workload dir
    # or tier. The union's population is derived, never hand-maintained.
    [ "$used" -eq "$ndecl" ] || { echo "  FAIL: declared rows=$ndecl applied=$used"; exit 2; }
    if [ "$fail" -eq 0 ]; then
        echo "no instruction-count regressions vs reference (declared max_ci; undeclared CI threshold; declared rows applied=$used; measured rows=$nrows)"
        echo "judged rows: named reference=$named_rows; candidate base=$base_rows"
    fi
    exit $fail ;;

esac

# Default (local): compare against the checked-in baseline. NOTE the baseline is
# environment-specific (whoever ran --update); for a cross-environment gate use
# --vs against a same-env reference build, which is what CI does.
#
# TWO-SIDED. A one-sided "more than +5% fails" check against a checked-in
# number decays silently: every improvement that lands without --update
# widens the gap, and the gate keeps printing ok while measuring less.
# Measured 2026-09-20: the baseline sat 6-36% ABOVE main on every workload,
# so a +30% regression on scalar_loop would have passed locally. An
# improvement past the threshold is therefore also a failure — "baseline is
# stale, run --update" — so the checked-in number cannot drift out from
# under the gate. --vs (CI) is unaffected: it diffs two same-env builds.
[ -f "$BASELINE" ] || { echo "no baseline — run: $0 --update"; exit 1; }
# Validate the same top-level glob as --update before invoking the profiler.
awk '
    BEGIN { for (i=2; i<ARGC; i++) { files[i]=ARGV[i]; ARGV[i]="" } }
    {
        if (NF != 2 || $2 !~ /^[1-9][0-9]*$/ || seen[$1]++) {
            print "invalid baseline row: " $0; bad=1
        }
        next
    }
    END {
        for (i=2; i<ARGC; i++) {
            name=files[i]; sub(/^.*\//, "", name); sub(/\.eigs$/, "", name)
            if (!(name in seen)) { print "missing baseline: " name; bad=1 }
            delete seen[name]
        }
        for (name in seen) { print "missing workload: " name; bad=1 }
        exit bad
    }
' "$BASELINE" "$DIR"/*.eigs || exit 1
fail=0; stale=0
while read -r name base; do
    f="$DIR/$name.eigs"
    cur=$(ir_of "$EIGS" "$f") || exit $?
    inc=$(pct "$cur" "$base")
    if [ $(( (cur - base) * 1000 )) -gt $(( FILE_THRESHOLD_PERMILLE * base )) ]; then
        echo "  REGRESSION: $name  Ir ${base} -> ${cur}  (+${inc}% > ${FILE_THRESHOLD_PCT}%)"; fail=1
    elif [ $(( (cur - base) * 1000 )) -lt $(( -FILE_THRESHOLD_PERMILLE * base )) ]; then
        echo "  STALE BASELINE: $name  Ir ${base} -> ${cur}  (${inc}%, gate would be measuring less)"; stale=1
    else
        echo "  ok: $name  Ir ${cur}  (${inc}% vs baseline)"
    fi
done < "$BASELINE"
if [ "$stale" -eq 1 ]; then
    echo "baseline is stale by more than ${FILE_THRESHOLD_PCT}% on at least one workload — run: $0 --update (and commit bench/baseline.txt)"
    fail=1
fi
[ "$fail" -eq 0 ] && echo "no instruction-count regressions (threshold ${FILE_THRESHOLD_PCT}%, two-sided)"
exit $fail
