#!/usr/bin/env bash
set -eu
[ "${1-}" = "--selftest" ] || { echo "usage: $0 --selftest" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d "${TMPDIR:-/tmp}/eigs-selftests-selection.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

seed=$tmp/seed
git init -q -b main "$seed"
cd "$seed"
git config user.email selftest@example.invalid
git config user.name selftest
mkdir -p tools/selftests.d docs .github/workflows
cp "$root/tools/selftests.sh" "$root/tools/selftest_registry.py" "$root/tools/host_probes.py" tools/
# selftests.sh sources the shared plan predicate; a fixture without it fails
# every scenario at load time (exit 1), which is what #2088's CI showed.
cp "$root/tools/child_plan.sh" tools/child_plan.sh
for name in candidate staged untracked unrelated; do
    cat >"tools/$name.sh" <<EOF
#!/usr/bin/env bash
if [ "\${1-}" = "--selftest" ]; then exit 0; fi
exit 2
EOF
done
cat >tools/ci.py <<'EOF'
import sys
if '--selftest' in sys.argv:
    raise SystemExit(0)
raise SystemExit(2)
EOF
echo 'feature.txt | timeout 5 bash tools/candidate.sh --selftest | requires: none' >tools/selftests.d/0.txt
echo 'staged.txt | timeout 5 bash tools/staged.sh --selftest | requires: none' >tools/selftests.d/1.txt
echo 'untracked.txt | timeout 5 bash tools/untracked.sh --selftest | requires: none' >tools/selftests.d/2.txt
echo '@pull_request unrelated.txt | timeout 5 bash tools/unrelated.sh --selftest | requires: none' >tools/selftests.d/3.txt
echo 'tools/ci.py | ci-step spec-lean python3 tools/ci.py --selftest | - | requires: none' >tools/selftests.d/4.txt
cat >.github/workflows/ci.yml <<'EOF'
jobs:
  spec-lean:
    steps:
      - name: Run external self-test
        run: python3 tools/ci.py --selftest
  gate-selftests:
    needs: [spec-lean]
    steps:
      - name: Require spec Lean success
        env:
          SPEC_LEAN_RESULT: ${{ needs.spec-lean.result }}
        run: test "$SPEC_LEAN_RESULT" = success
EOF
for n in $(seq 1 100); do : >"docs/$n"; done
printf 'base\n' >feature.txt
printf 'base\n' >staged.txt
printf 'base\n' >conflict.txt
git add . && git commit -qm base
git branch topic
printf '# incoming registry comment\n' >>tools/selftests.d/0.txt
printf 'main\n' >conflict.txt
git add . && git commit -qm incoming
base=$(git rev-parse HEAD)
git switch -q topic
printf 'topic\n' >feature.txt
printf 'topic\n' >conflict.txt
git add . && git commit -qm topic

passed=0
failed=0
run_case() {
    name=$1 expected_rc=$2 expected_count=$3 expected_text=$4
    shift 4
    work=$tmp/$name
    git clone -q "$seed" "$work"
    cd "$work"
    git config user.email selftest@example.invalid
    git config user.name selftest
    git switch -q topic
    set +e
    "$@" >setup.out 2>&1
    setup_rc=$?
    GITHUB_ACTIONS=${fixture_actions-} GITHUB_EVENT_NAME=${fixture_event-} \
        timeout 20 bash tools/selftests.sh --changed "$base" --list >actual.out 2>&1
    actual_rc=$?
    set -e
    observed_count=$(grep -Ec '^timeout [0-9]+ ' actual.out || :)
    if [ "$setup_rc" -eq 0 ] && [ "$actual_rc" -eq "$expected_rc" ] &&
       [ "$observed_count" -eq "$expected_count" ] && grep -Fq "$expected_text" actual.out; then
        echo "  PASS: $name expected_rc=$expected_rc observed_rc=$actual_rc expected_count=$expected_count observed_count=$observed_count"
        passed=$((passed + 1))
    else
        echo "  FAIL: $name setup_rc=$setup_rc expected_rc=$expected_rc observed_rc=$actual_rc expected_count=$expected_count observed_count=$observed_count reason=receipt-mismatch"
        sed 's/^/    /' setup.out actual.out
        failed=$((failed + 1))
    fi
}

pending_resolved() {
    git merge -q --no-commit "$base" || :
    printf 'topic resolved\n' >conflict.txt && git add conflict.txt
}
pending_unresolved() { git merge -q --no-commit "$base" || :; }
registry_conflict() {
    printf '# topic registry comment\n' >>tools/selftests.d/0.txt
    git add tools/selftests.d/0.txt && git commit -qm registry-topic
    git merge -q --no-commit "$base" || :
}
pending_staged_restored() {
    pending_resolved
    printf 'staged\n' >staged.txt && git add staged.txt
    git show "$base:staged.txt" >staged.txt
    printf 'new\n' >untracked.txt
}
ordinary_dirty() {
    git reset -q --hard "$base"
    printf 'dirty\n' >feature.txt
    printf 'staged\n' >staged.txt && git add staged.txt
    printf 'new\n' >untracked.txt
}
registry_edit() {
    git merge -q --no-commit "$base" || :
    printf 'topic resolved\n' >conflict.txt && git add conflict.txt
    printf '# candidate registry edit\n' >>tools/selftests.d/0.txt
    git add tools/selftests.d/0.txt
}
committed_merge() {
    git merge -q --no-commit "$base" || :
    printf 'topic resolved\n' >conflict.txt && git add conflict.txt
    git commit -qm merge
}
fragment_edit() { printf '# changed row\n' >>tools/selftests.d/1.txt; }
fragment_add() {
    cp tools/staged.sh tools/new.sh
    echo 'never.txt | timeout 5 bash tools/new.sh --selftest | requires: none' >tools/selftests.d/new.txt
}
fragment_delete() { rm tools/untracked.sh tools/selftests.d/2.txt; }
ci_step_real() { printf '# select all rows\n' >>tools/selftests.d/0.txt; }
ci_step_unknown_job() {
    python3 -c "p='tools/selftests.d/4.txt'; s=open(p).read(); open(p,'w').write(s.replace('ci-step spec-lean', 'ci-step absent-job'))"
}
ci_step_wrong_command() {
    python3 -c "p='tools/selftests.d/4.txt'; s=open(p).read(); open(p,'w').write(s.replace('python3 tools/ci.py --selftest', 'python3 tools/ci.py --selftest-wrong'))"
}
ci_step_not_needed() {
    python3 -c "p='.github/workflows/ci.yml'; s=open(p).read(); open(p,'w').write(s.replace('needs: [spec-lean]', 'needs: [scope]'))"
}
# The tree's own aggregator in place of the fixture's (#2580): its spec Lean step, and the comment
# between its two Require steps, which names `test "$VAR" = success`. With `untested`, the spec Lean
# step loses its `if ! test "$VAR" = success; then ... fi` block; a comment that names the test does
# not stand in for it. The sites are read from the tree's ci.yml.
ci_step_tree_gate() {
    printf '# select all rows\n' >>tools/selftests.d/0.txt
    python3 - "$root/.github/workflows/ci.yml" "${1-}" <<'PY'
import re, sys
src, mode = sys.argv[1:]
s = open(src).read()
keys = list(re.finditer(r"^  [A-Za-z0-9_-]+:", s, re.M))
at = [k for k, m in enumerate(keys) if s[m.start():m.end() + 1] == "  gate-selftests:\n"]
if len(at) != 1:
    sys.exit("plant site moved: no one gate-selftests job")
block = s[keys[at[0]].start():keys[at[0] + 1].start() if at[0] + 1 < len(keys) else len(s)]
if mode == "untested":
    var = re.findall(r"^ +(\w+): \$\{\{ needs\.spec-lean\.result \}\}$", block, re.M)
    test = list(re.finditer(r'^( +)if ! test "\$%s" = success; then\n(?:.*\n)*?\1fi\n' % (var[0] if len(var) == 1 else "-"), block, re.M))
    if len(test) != 1:
        sys.exit("plant site moved: no one spec Lean success test")
    block = block[:test[0].start()] + block[test[0].end():]
p = ".github/workflows/ci.yml"
f = open(p).read()
open(p, "w").write(f[:f.index("  gate-selftests:\n")] + block)
PY
}
ci_step_tree_gate_untested() { ci_step_tree_gate untested; }

# The unrelated row is selected on every hosted PR, including a change that
# matches none of its paths. A local precheck and the merge queue use paths.
fixture_actions=true fixture_event=pull_request run_case hosted-pr 0 2 'tools/unrelated.sh --selftest' :
fixture_actions=true fixture_event=merge_group run_case hosted-queue 0 1 'tools/candidate.sh --selftest' :
fixture_event=pull_request run_case local-precheck 0 1 'tools/candidate.sh --selftest' :
fixture_actions=true fixture_event=merge_group run_case queue-edit 0 2 'tools/staged.sh --selftest' fragment_edit
fixture_actions=true fixture_event=merge_group run_case queue-add 0 2 'tools/new.sh --selftest' fragment_add
fixture_actions=true fixture_event=merge_group run_case queue-delete 0 3 '4 self-tests selected' fragment_delete
fixture_actions=true fixture_event=pull_request run_case pr-edit 0 4 '5 self-tests selected' fragment_edit
run_case pending-resolved 0 1 '1 self-tests selected' pending_resolved
run_case pending-unresolved 2 0 'unresolved merge' pending_unresolved
run_case registry-conflict 2 0 'unresolved merge' registry_conflict
run_case pending-staged-restored 0 3 'tools/staged.sh --selftest' pending_staged_restored
base='' run_case empty-base 2 0 "INSTRUMENT ERROR: --changed base '' does not resolve to a commit" :
run_case ordinary-dirty 0 3 '3 self-tests selected' ordinary_dirty
run_case candidate-registry-edit 0 4 '5 self-tests selected' registry_edit
run_case committed-merge 0 1 '1 self-tests selected' committed_merge
run_case ci-step-real 0 4 'covered by CI job spec-lean' ci_step_real
run_case ci-step-unknown-job 2 0 "CI job 'absent-job' is missing" ci_step_unknown_job
run_case ci-step-wrong-command 2 0 "command is missing from CI job 'spec-lean'" ci_step_wrong_command
run_case ci-step-not-needed 2 0 "does not need CI job 'spec-lean'" ci_step_not_needed
run_case ci-step-tree-gate 0 4 'covered by CI job spec-lean' ci_step_tree_gate
run_case ci-step-tree-gate-untested 2 0 "gate-selftests has no Require success check for CI job 'spec-lean'" ci_step_tree_gate_untested

# Prove schema validation, fail-before-first-row and opt-in local accounting
# against the real driver. A nonexistent CLANG makes this host-independent.
no_declaration() { sed 's/ | requires: none$//' tools/selftests.d/0.txt >row && mv row tools/selftests.d/0.txt; }
bad_declaration() { sed 's/requires: none$/requires: nonexistent/' tools/selftests.d/0.txt >row && mv row tools/selftests.d/0.txt; }
run_case no-declaration 2 0 '0.txt:1: missing requires:' no_declaration
run_case bad-declaration 2 0 '0.txt:1: unknown host requirement: nonexistent' bad_declaration
git clone -q "$seed" "$tmp/requirements"
cd "$tmp/requirements"
sed 's/requires: none$/requires: clang/' tools/selftests.d/1.txt >row
mv row tools/selftests.d/1.txt
sed '2i\
touch ran-first' tools/candidate.sh >row
mv row tools/candidate.sh
host_run() {
    local expected=$1 actions=$2 rc=0
    shift 2
    GITHUB_ACTIONS=$actions CLANG="$PWD/no-clang" timeout 20 bash tools/selftests.sh --all "$@" >actual.out 2>&1 || rc=$?
    [ "$rc" -eq "$expected" ]
}
if host_run 2 false && grep -Fq 'tools/staged.sh: clang' actual.out && [ ! -e ran-first ] &&
   host_run 2 true --allow-missing && grep -Fq 'only for local runs' actual.out && [ ! -e ran-first ] &&
   host_run 0 false --allow-missing && [ -e ran-first ] &&
   grep -Fxq 'selftests: SKIP: tools/staged.sh missing clang' actual.out &&
   grep -Fq 'selftests: 4 passed, 0 failed, 1 not run;' actual.out; then
    echo '  PASS: preflight refuses the selection before the first row, explicit local runs count skipped rows'
    passed=$((passed + 1))
else
    echo '  FAIL: host requirement preflight or accounting'
    cat actual.out
    failed=$((failed + 1))
fi

# Run passing fixture rows through the real command path, but supply a clock
# with exact durations: two above half their bound, one below, one exactly at
# half. Wall-clock sleeps would make this reporting test sensitive to CI load.
git clone -q "$seed" "$tmp/time-bound-report"
cd "$tmp/time-bound-report"
python3 - <<'PY'
from pathlib import Path
p = Path('tools/selftests.sh')
s = p.read_text()
s = s.replace('from pathlib import Path\n',
              'from pathlib import Path\n'
              'time.monotonic = iter([0, 3, 3, 4, 4, 10, 10, 12.5]).__next__\n', 1)
p.write_text(s)
p = Path('tools/selftests.d/2.txt')
p.write_text(p.read_text().replace('timeout 5 bash tools/untracked.sh',
                                   'timeout 8 bash tools/untracked.sh'))
PY
set +e
timeout 20 bash tools/selftests.sh --all >actual.out 2>&1
actual_rc=$?
set -e
cat >expected-report.out <<'EOF'
selftests: time-bound report (>50% of bound; advisory only): 2 passing rows
  HEADROOM: tools/candidate.sh 3.00s / 5s (60.0%)
  HEADROOM: tools/untracked.sh 6.00s / 8s (75.0%)
EOF
tail -3 actual.out >actual-report.out
if [ "$actual_rc" -eq 0 ] && cmp -s expected-report.out actual-report.out &&
   [ "$(grep -c '^selftests: time-bound report ' actual.out)" -eq 1 ] &&
   [ "$(grep -c '^  HEADROOM:' actual.out)" -eq 2 ] &&
   grep -Fq 'selftests: 5 passed, 0 failed;' actual.out; then
    echo '  PASS: time-bound-report names every passing row above half, excludes below/equal, and is printed last'
    passed=$((passed + 1))
else
    echo "  FAIL: time-bound-report expected_rc=0 observed_rc=$actual_rc reason=receipt-mismatch"
    sed 's/^/    /' actual.out
    failed=$((failed + 1))
fi
# The job budget (#2580). A supplied clock again: every row takes STEP
# seconds. Only a CI worker's run is judged, `--changed` on Actions: just over
# the budget (2,852 s of rows plus 750 s of overhead, past two thirds of
# 5,400 s) a pull request's or a dispatch's run fails, names the job budget and
# points at docs/internals/CI.md, the merge queue's only warns, and a local run only
# prints the line, as does a run with GITHUB_EVENT_NAME set but not
# GITHUB_ACTIONS; exactly at the budget (2,850 s) it passes. nightly.yml's
# `--all`, scheduled or dispatched, only prints. Rows of 2,850.4 s print as 2850s and are within: the
# budget is judged on the whole seconds it prints. The clock edit leaves tools/selftests.sh changed,
# so `--changed` selects every row: four timed rows sum to 4*STEP.
# budget_fixture makes the clone, budget_args are the driver's arguments and
# budget_passed is the passed count its summary must show.
seed_clone() { git clone -q "$seed" "$1"; }
# A fixture clone with a plant row of its own.
plants_fixture() {
    git clone -q "$seed" "$1"
    printf '#!/usr/bin/env bash\nif [ "${1-}" = "--selftest" ]; then exit 0; fi\nexit 2\n' >"$1/tools/phase2_plants.sh"
    printf 'plants.txt | timeout 5 bash tools/phase2_plants.sh --selftest | requires: none\n' >"$1/tools/selftests.d/plants.txt"
}
budget_fixture=seed_clone budget_args="--changed $base" budget_passed=5
budget_case() {   # budget_case STEP RC GREP-FIXED [ABSENT-FIXED] -- env...
    local step="$1" want_rc="$2" want="$3" absent="$4" dir rc
    shift 4
    dir="$tmp/job-budget-$step-$want_rc-$(printf '%s' "$budget_fixture $budget_args $*" | tr -c 'a-z' '-')"
    "$budget_fixture" "$dir"
    ( cd "$dir"
      python3 - "$step" <<'PY'
import sys
from pathlib import Path
p = Path('tools/selftests.sh')
s = p.read_text()
s = s.replace('from pathlib import Path\n',
              'from pathlib import Path\n'
              'import itertools\n'
              'time.monotonic = itertools.count(0, %s).__next__\n' % sys.argv[1], 1)
p.write_text(s)
PY
      set +e
      # shellcheck disable=SC2086 # budget_args is a word list
      env -u GITHUB_ACTIONS -u GITHUB_EVENT_NAME "$@" timeout 20 bash tools/selftests.sh $budget_args > actual.out 2>&1
      echo "$?" > rc.out )
    rc=$(cat "$dir/rc.out")
    if [ "$rc" -eq "$want_rc" ] && grep -Fq -- "$want" "$dir/actual.out" &&
       grep -Fq "selftests: $budget_passed passed, 0 failed;" "$dir/actual.out" &&
       { [ -z "$absent" ] || ! grep -Fq -- "$absent" "$dir/actual.out"; }; then
        return 0
    fi
    echo "    job-budget STEP=$step fixture=$budget_fixture args=[$budget_args] env=[$*] expected_rc=$want_rc observed_rc=$rc want=[$want] absent=[$absent]"
    sed 's/^/      /' "$dir/actual.out"
    return 1
}
if budget_case 713 1 'FAIL: job budget: the rows took 2852s; with 750s of overhead the job passes 67% of the merge queue'"'"'s 5400s limit (#2580); what to do: docs/internals/CI.md#when-the-job-budget-fails' '::warning::' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request &&
   budget_case 713 1 'FAIL: job budget: the rows took 2852s' '::warning::' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=workflow_dispatch &&
   budget_case 713 0 '::warning::gate self-tests (changed rows): the rows took 2852s' 'FAIL: job budget' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=merge_group &&
   budget_case 713 0 'selftests: job budget: rows 2852s + overhead 750s = 3602s, 67% of the merge queue'"'"'s 5400s limit; budget 67% (3600s): OVER' 'FAIL: job budget' &&
   budget_case 713 0 'budget 67% (3600s): OVER' 'FAIL: job budget' GITHUB_EVENT_NAME=pull_request &&
   budget_case 712.5 0 'rows 2850s + overhead 750s = 3600s, 67% of the merge queue'"'"'s 5400s limit; budget 67% (3600s): within' 'FAIL: job budget' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request &&
   budget_case 712.6 0 'rows 2850s + overhead 750s = 3600s, 67% of the merge queue'"'"'s 5400s limit; budget 67% (3600s): within' 'FAIL: job budget' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request; then
    echo '  PASS: job-budget: a worker'"'"'s run (--changed on Actions) fails over two thirds of the queue limit on a PR or dispatch, warns in the queue, prints locally and without GITHUB_ACTIONS, passes at the budget, judged on the seconds it prints'
    passed=$((passed + 1))
else
    echo '  FAIL: job-budget'
    failed=$((failed + 1))
fi
# nightly.yml runs `--all` on a schedule and on workflow_dispatch: never a
# worker's run, so over the budget it prints OVER and neither fails nor warns.
budget_args='--all'
if budget_case 775 0 'budget 67% (3600s): OVER' 'the rows took' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=workflow_dispatch &&
   budget_case 775 0 'budget 67% (3600s): OVER' 'the rows took' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=schedule; then
    echo '  PASS: job-budget-nightly: --all over the budget, dispatched or scheduled, only prints'
    passed=$((passed + 1))
else
    echo '  FAIL: job-budget-nightly'
    failed=$((failed + 1))
fi
# Each CI worker states its own shard's budget: the same rule, on the shard's
# rows only, so neither worker loses the check the unsharded run keeps.
budget_args="--changed $base --shard rows"
if budget_case 713 1 'FAIL: job budget (shard rows): the rows took 2852s' '::warning::' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request &&
   budget_case 713 0 '::warning::gate self-tests (changed rows) (shard rows): the rows took 2852s' 'FAIL: job budget' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=merge_group &&
   budget_fixture=plants_fixture budget_args="--changed $base --shard plants" budget_passed=1 &&
   budget_case 2852 1 'FAIL: job budget (shard plants): the rows took 2852s' '::warning::' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request &&
   budget_fixture=seed_clone budget_passed=0 &&
   budget_case 713 0 'selftests: job budget (shard plants): rows 0s + overhead 750s = 750s' 'FAIL: job budget' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request; then
    echo '  PASS: job-budget-shard: each worker fails its own shard over budget on a PR, the rows worker warns in the queue, and an empty shard is within'
    passed=$((passed + 1))
else
    echo '  FAIL: job-budget-shard'
    failed=$((failed + 1))
fi

# The shards partition the rows (#2580). CI runs each shard in a worker of
# its own; every selected row must run in exactly one of them. The shard list
# is the driver's own (the JSON matrix nightly.yml consumes). partition DIR OUT
# PLANTS-ERE lists DIR's
# rows unsharded and per shard into OUT. It passes when the shards' lines
# together are exactly the unsharded lines (a row in none is missing, one in
# two is doubled) and the plants shard is one row, matching PLANTS-ERE.
partition() {
    local dir="$1" out="$2" plants_re="$3" shard shards
    mkdir -p "$out"
    timeout 20 bash "$dir/tools/selftests.sh" --all --list >"$out/all" 2>&1 || { sed 's/^/    /' "$out/all"; return 2; }
    timeout 20 bash "$dir/tools/selftests.sh" --shards-json >"$out/names" || return 2
    shards=$(python3 -c 'import json, sys; print(*json.load(sys.stdin))' <"$out/names") || return 2
    case " $shards " in *" plants "*) ;; *) shards="" ;; esac
    case " $shards " in *" rows "*) ;; *) shards="" ;; esac
    [ -n "$shards" ] || { echo "    the driver names no shard list with plants and rows:"; sed 's/^/      /' "$out/names"; return 2; }
    : >"$out/sharded"
    for shard in $shards; do
        timeout 20 bash "$dir/tools/selftests.sh" --all --list --shard "$shard" >"$out/shard" 2>&1 ||
            { sed 's/^/    /' "$out/shard"; return 2; }
        grep -v '^selftests: ' "$out/shard" >>"$out/sharded" || true
        if [ "$shard" = plants ]; then cp "$out/shard" "$out/shard.plants"; fi
    done
    grep -v '^selftests: ' "$out/all" | LC_ALL=C sort >"$out/want"
    LC_ALL=C sort "$out/sharded" >"$out/got"
    if ! cmp -s "$out/want" "$out/got"; then
        echo "    the shards ($shards) do not partition the rows (< in no shard, > in two):"
        diff "$out/want" "$out/got" | grep '^[<>]' | sed 's/^/      /'
        return 1
    fi
    if [ "$(grep -vc '^selftests: ' "$out/shard.plants")" -ne 1 ] || ! grep -Eq "$plants_re" "$out/shard.plants"; then
        echo "    the plants shard is not one row matching $plants_re:"
        sed 's/^/      /' "$out/shard.plants"
        return 1
    fi
}
fixture_row='timeout 5 bash tools/phase2_plants.sh --selftest'
plants_fixture "$tmp/shard-partition"
set +e; partition "$tmp/shard-partition" "$tmp/shard-partition.out" "^$fixture_row\$" >"$tmp/shard-partition.log" 2>&1; rc=$?; set -e
if [ "$rc" -eq 0 ] && [ "$(grep -c . "$tmp/shard-partition.out/want")" -eq 6 ]; then
    echo '  PASS: shard-partition: the fixture'"'"'s 6 rows are each in exactly one shard, and plants holds the plant row'
    passed=$((passed + 1))
else
    echo "  FAIL: shard-partition rc=$rc"; sed 's/^/    /' "$tmp/shard-partition.log"
    failed=$((failed + 1))
fi
# The real registry: run from the tree under test, read-only.
set +e; partition "$root" "$tmp/shard-tree.out" '^timeout [0-9]+ bash tools/phase2_plants[.]sh --selftest$' >"$tmp/shard-tree.log" 2>&1; rc=$?; set -e
if [ "$rc" -eq 0 ]; then
    echo "  PASS: shard-partition-tree: this tree's $(grep -c . "$tmp/shard-tree.out/want") rows are each in exactly one shard, and plants holds tools/phase2_plants.sh"
    passed=$((passed + 1))
else
    echo "  FAIL: shard-partition-tree rc=$rc"; sed 's/^/    /' "$tmp/shard-tree.log"
    failed=$((failed + 1))
fi
# Planted drivers: each must turn the partition red, naming the row it moved.
# edit_file FILE OLD NEW replaces OLD, which must occur exactly once: a plant
# whose site moved fails its case.
edit_file() {
    python3 -c '
import sys
p, old, new = sys.argv[1:]
s = open(p).read()
if s.count(old) != 1:
    sys.exit("plant site moved: %r occurs %d times in %s" % (old, s.count(old), p))
open(p, "w").write(s.replace(old, new))' "$@"
}
shard_plant_case() {   # shard_plant_case NAME OLD NEW ROW
    local name="$1" old="$2" new="$3" row="$4" dir="$tmp/$1" rc
    plants_fixture "$dir"
    if ! edit_file "$dir/tools/selftests.sh" "$old" "$new" >"$dir.log" 2>&1; then
        echo "  FAIL: $name: the plant did not apply"; sed 's/^/    /' "$dir.log"
        failed=$((failed + 1)); return 0
    fi
    set +e; partition "$dir" "$dir.out" "^$fixture_row\$" >"$dir.log" 2>&1; rc=$?; set -e
    if [ "$rc" -eq 1 ] && grep -Fq -- "$row" "$dir.log"; then
        echo "  PASS: $name: the planted driver fails the partition, naming the row: $(grep -F -- "$row" "$dir.log" | head -1 | sed 's/^ *//')"
        passed=$((passed + 1))
    else
        echo "  FAIL: $name: the planted driver was not caught (rc=$rc)"; sed 's/^/    /' "$dir.log"
        failed=$((failed + 1))
    fi
}
shard_plant_case shard-plant-dropped "    return SHARDS.get(target, DEFAULT_SHARD)" \
    "    return SHARDS.get(target, DEFAULT_SHARD) if target != 'tools/unrelated.sh' else None" \
    '< timeout 5 bash tools/unrelated.sh --selftest'
shard_plant_case shard-plant-both "if shard_of(r[2]) == shard]" \
    "if shard_of(r[2]) == shard or r[2] == 'tools/phase2_plants.sh']" \
    "> $fixture_row"
# A shard that does not exist is refused. Both the nightly matrix and the
# diagnostic must list every declared shard, including a future empty one.
driver="$tmp/shard-partition/tools/selftests.sh"
shards=$(python3 - "$driver" <<'PY'
import ast, sys
with open(sys.argv[1]) as src:
    declaration, = (line for line in src if line.startswith('SHARD_NAMES = '))
print(*ast.literal_eval(declaration.split('=', 1)[1].strip()))
PY
)
unknown=plant
while [[ " $shards " == *" $unknown "* ]]; do unknown=$unknown-x; done
rc=0
timeout 20 bash "$driver" --all --list --shard "$unknown" >"$tmp/shard-unknown.log" 2>&1 || rc=$?
if [ "$rc" -eq 2 ] && grep -Fxq "selftests: INSTRUMENT ERROR: --shard takes one of: $shards" "$tmp/shard-unknown.log" &&
   python3 -c 'import json, sys; sys.exit(json.load(sys.stdin) != sys.argv[1].split())' "$shards" <"$tmp/shard-partition.out/names"; then
    echo "  PASS: shard-unknown: --shard $unknown is an instrument error"
    passed=$((passed + 1))
else
    echo "  FAIL: shard-unknown rc=$rc"; sed 's/^/    /' "$tmp/shard-unknown.log"
    failed=$((failed + 1))
fi
# A shard renamed in SHARD_NAMES but not in DEFAULT_SHARD would leave every row outside SHARDS in a
# shard no worker runs, with every worker green. The driver refuses it on every call, --list included.
# The site is read from the file: the default shard's name is renamed in the SHARD_NAMES line only.
dir="$tmp/shard-default-renamed"
plants_fixture "$dir"
python3 - "$dir/tools/selftests.sh" <<'PY' >"$dir.log" 2>&1 || :
import re, sys
p = sys.argv[1]
s = open(p).read()
d = re.findall(r"^DEFAULT_SHARD = '([\w-]+)'$", s, re.M)
line = re.findall(r"^SHARD_NAMES = \(.*\)$", s, re.M)
if len(d) != 1 or len(line) != 1 or line[0].count(f"'{d[0]}'") != 1:
    sys.exit("plant site moved: DEFAULT_SHARD or SHARD_NAMES")
open(p, "w").write(s.replace(line[0], line[0].replace(f"'{d[0]}'", f"'{d[0]}-renamed'")))
PY
set +e; timeout 20 bash "$dir/tools/selftests.sh" --all --list >>"$dir.log" 2>&1; rc=$?; set -e
if [ "$rc" -eq 2 ] && grep -Eq "^selftests: INSTRUMENT ERROR: DEFAULT_SHARD '[^']+' is not in SHARD_NAMES" "$dir.log" &&
   [ "$(grep -c '^timeout ' "$dir.log")" -eq 0 ]; then
    echo '  PASS: shard-default-renamed: a DEFAULT_SHARD that is not in SHARD_NAMES is an instrument error, even for --list'
    passed=$((passed + 1))
else
    echo "  FAIL: shard-default-renamed rc=$rc"; sed 's/^/    /' "$dir.log"
    failed=$((failed + 1))
fi
# A bad name anywhere in the declaration must fail before even an unsharded
# listing. Start each case with the real declaration so existing shards stay valid.
dir="$tmp/shard-name-invalid"
plants_fixture "$dir"
bad_names=0
for bad in '' 2phase -extra _extra Phase 'two words' 'row/2' 'row.2' 'rowé'; do
    cp "$driver" "$dir/tools/selftests.sh"
    edit_file "$dir/tools/selftests.sh" 'SHARD_NAMES = (' "SHARD_NAMES = ('$bad', "
    rc=0
    timeout 20 bash "$dir/tools/selftests.sh" --all --list >"$dir.log" 2>&1 || rc=$?
    if [ "$rc" -ne 2 ] || ! grep -Fq "invalid shard name '$bad' in SHARD_NAMES" "$dir.log"; then
        echo "    invalid name '$bad': rc=$rc"; sed 's/^/      /' "$dir.log"
        bad_names=$((bad_names + 1))
    fi
done
if [ "$bad_names" -eq 0 ]; then
    echo '  PASS: shard-name-invalid: invalid SHARD_NAMES entries are instrument errors on --list'
    passed=$((passed + 1))
else
    echo "  FAIL: shard-name-invalid: $bad_names cases"
    failed=$((failed + 1))
fi
echo "SELFTEST_SELECTION: $passed passed, $failed failed, 35 declared"
[ "$failed" -eq 0 ]
