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
mkdir -p tools docs .github/workflows
cp "$root/tools/selftests.sh" tools/selftests.sh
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
cat >tools/selftests.txt <<'EOF'
feature.txt | timeout 5 bash tools/candidate.sh --selftest
staged.txt | timeout 5 bash tools/staged.sh --selftest
untracked.txt | timeout 5 bash tools/untracked.sh --selftest
unrelated.txt | timeout 5 bash tools/unrelated.sh --selftest
tools/ci.py | ci-step spec-lean python3 tools/ci.py --selftest | -
EOF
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
printf '# incoming registry comment\n' >>tools/selftests.txt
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
    printf '# topic registry comment\n' >>tools/selftests.txt
    git add tools/selftests.txt && git commit -qm registry-topic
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
    printf '# candidate registry edit\n' >>tools/selftests.txt
    git add tools/selftests.txt
}
committed_merge() {
    git merge -q --no-commit "$base" || :
    printf 'topic resolved\n' >conflict.txt && git add conflict.txt
    git commit -qm merge
}
ci_step_real() { printf '# select all rows\n' >>tools/selftests.txt; }
ci_step_unknown_job() {
    python3 -c "p='tools/selftests.txt'; s=open(p).read(); open(p,'w').write(s.replace('ci-step spec-lean', 'ci-step absent-job'))"
}
ci_step_wrong_command() {
    python3 -c "p='tools/selftests.txt'; s=open(p).read(); open(p,'w').write(s.replace('python3 tools/ci.py --selftest', 'python3 tools/ci.py --selftest-wrong'))"
}
ci_step_not_needed() {
    python3 -c "p='.github/workflows/ci.yml'; s=open(p).read(); open(p,'w').write(s.replace('needs: [spec-lean]', 'needs: [scope]'))"
}

run_case pending-resolved 0 1 '1 self-tests selected' pending_resolved
run_case pending-unresolved 2 0 'unresolved merge' pending_unresolved
run_case registry-conflict 2 0 'unresolved merge' registry_conflict
run_case pending-staged-restored 0 3 'tools/staged.sh --selftest' pending_staged_restored
run_case ordinary-dirty 0 3 '3 self-tests selected' ordinary_dirty
run_case candidate-registry-edit 0 4 '5 self-tests selected' registry_edit
run_case committed-merge 0 1 '1 self-tests selected' committed_merge
run_case ci-step-real 0 4 'covered by CI job spec-lean' ci_step_real
run_case ci-step-unknown-job 2 0 "CI job 'absent-job' is missing" ci_step_unknown_job
run_case ci-step-wrong-command 2 0 "command is missing from CI job 'spec-lean'" ci_step_wrong_command
run_case ci-step-not-needed 2 0 "does not need CI job 'spec-lean'" ci_step_not_needed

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
p = Path('tools/selftests.txt')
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
# seconds, so four timed rows sum to 4*STEP. Over the budget (3,100 s of rows
# plus 600 s of overhead, past two thirds of 5,400 s) a pull request's run
# fails and names the job budget, the merge queue's only warns, and a local
# run only prints the line; exactly at the budget (3,000 s) it passes.
budget_case() {   # budget_case STEP RC GREP-FIXED [ABSENT-FIXED] -- env...
    local step="$1" want_rc="$2" want="$3" absent="$4" dir rc
    shift 4
    dir="$tmp/job-budget-$step-$want_rc-$(printf '%s' "$*" | tr -c 'a-z' '-')"
    git clone -q "$seed" "$dir"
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
      env -u GITHUB_ACTIONS -u GITHUB_EVENT_NAME "$@" timeout 20 bash tools/selftests.sh --all > actual.out 2>&1
      echo "$?" > rc.out )
    rc=$(cat "$dir/rc.out")
    if [ "$rc" -eq "$want_rc" ] && grep -Fq -- "$want" "$dir/actual.out" &&
       grep -Fq 'selftests: 5 passed, 0 failed;' "$dir/actual.out" &&
       { [ -z "$absent" ] || ! grep -Fq -- "$absent" "$dir/actual.out"; }; then
        return 0
    fi
    echo "    job-budget STEP=$step env=[$*] expected_rc=$want_rc observed_rc=$rc want=[$want] absent=[$absent]"
    sed 's/^/      /' "$dir/actual.out"
    return 1
}
if budget_case 775 1 'FAIL: job budget: the rows took 3100s' '::warning::' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request &&
   budget_case 775 1 'FAIL: job budget: the rows took 3100s' '::warning::' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=workflow_dispatch &&
   budget_case 775 0 '::warning::gate self-tests (changed rows): the rows took 3100s' 'FAIL: job budget' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=merge_group &&
   budget_case 775 0 'selftests: job budget: rows 3100s + overhead 600s = 3700s, 69% of the merge queue'"'"'s 5400s limit; budget 67% (3600s): OVER' 'FAIL: job budget' &&
   budget_case 750 0 'rows 3000s + overhead 600s = 3600s, 67% of the merge queue'"'"'s 5400s limit; budget 67% (3600s): within' 'FAIL: job budget' GITHUB_ACTIONS=true GITHUB_EVENT_NAME=pull_request; then
    echo '  PASS: job-budget fails a PR or dispatch run over two thirds of the queue limit, warns in the queue, prints locally, passes at the budget'
    passed=$((passed + 1))
else
    echo '  FAIL: job-budget'
    failed=$((failed + 1))
fi
echo "SELFTEST_SELECTION: $passed passed, $failed failed, 13 declared"
[ "$failed" -eq 0 ]
