#!/bin/bash
# --test --trace-on-fail (#394, #3382). A failing test keeps its tape
# and prints a replay command. Compare the random value and exit code
# under the default settings, with the JIT disabled, and in strict replay.
set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
EIGS="$TESTS_DIR/../src/eigenscript"
. "$TESTS_DIR/lsan_classify.sh" || exit 1
PASS=0; FAIL=0
pass(){ echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail(){ echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

echo "=== --test --trace-on-fail ==="
WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs_trace_on_fail.XXXXXX") || exit 1
trap 'rm -rf "$WORK"' EXIT
SCRATCH="$WORK/runner's tapes"
mkdir "$SCRATCH" || exit 1
clean_exit() {
    [ "$1" -eq "$2" ] && [ "$(lsan_classify_name "$3")" = none ]
}

# #3382: check the file exists before write_text could create it itself.
cat > "$WORK/mktemp.eigs" <<'EIGS'
try:
    path is mktemp of null
    assert of [is_file of path, "mktemp did not create a file"]
    write_text of [path, "a note"]
    print of path
    remove_file of path
catch err:
    print of err.kind
    print of err.message
EIGS
check_mktemp() {
    local label=$1 dir=$2 out rc
    shift 2
    out=$(env "$@" "$EIGS" "$WORK/mktemp.eigs" 2>&1); rc=$?
    if clean_exit 0 "$rc" "$out" && [[ "$out" == "$dir"/eigen_?????? ]]; then
        pass "mktemp creates a writable file with TMPDIR $label"
    else
        fail "mktemp with TMPDIR $label (rc=$rc): $out"
    fi
}
check_mktemp set "$SCRATCH" TMPDIR="$SCRATCH/"
check_mktemp empty /tmp TMPDIR=
check_mktemp unset /tmp -u TMPDIR

# A regular file yields ENOTDIR even as root. No fallback to /tmp is allowed.
BAD="$WORK/not a directory"
: > "$BAD" || exit 1
ERR=$(LC_ALL=C TMPDIR="$BAD" "$EIGS" "$WORK/mktemp.eigs" 2>&1); rc=$?
if clean_exit 0 "$rc" "$ERR" &&
   [[ "$ERR" == $'io\nmktemp: '* && "$ERR" == *"$BAD"* && "$ERR" == *"Not a directory"* ]]; then
    pass "mktemp raises io with the directory and OS reason"
else
    fail "mktemp creation error (rc=$rc): $ERR"
fi

cat > "$WORK/test_flaky.eigs" <<'EIGS'
r is random of null
print of ("roll: " + (str of r))
assert of [r > 2.0, "deliberate failure — random is in [0,1)"]
EIGS

OUT=$(TMPDIR="$SCRATCH" "$EIGS" --test --trace-on-fail "$WORK/test_flaky.eigs" 2>&1); rc=$?
# Parse the printed shell words without executing the command.
TAPE=$(python3 -c '
import os, shlex, sys
for line in sys.stdin:
    if line.lstrip().startswith("replay: EIGS_REPLAY="):
        _, assignment, exe, test = shlex.split(line)
        if os.path.samefile(exe, sys.argv[1]) and os.path.samefile(test, sys.argv[2]):
            print(assignment.partition("=")[2])
' "$EIGS" "$WORK/test_flaky.eigs" <<< "$OUT")
if clean_exit 1 "$rc" "$OUT" && [[ "$TAPE" == "$SCRATCH"/eigen_?????? && -s "$TAPE" ]]; then
    pass "failure prints a replay command for its tape in TMPDIR"
else
    fail "missing or unusable replay command (rc=$rc): $OUT"
fi

REC=$(awk '$1 == "roll:" { print $2; exit }' <<< "$OUT")

# A fresh run would draw a different roll. Check the original failing
# exit and the recorded value in all three modes.
check_replay() {
    local mode=$1 out rc roll
    shift
    out=$(env "$@" EIGS_REPLAY="$TAPE" "$EIGS" "$WORK/test_flaky.eigs" 2>&1); rc=$?
    roll=$(awk '$1 == "roll:" { print $2; exit }' <<< "$out")
    if clean_exit 1 "$rc" "$out" && [ -n "$REC" ] && [ "$REC" = "$roll" ] &&
       ! grep -qiE "mismatch|aborting" <<< "$out"; then
        pass "replay reproduces recorded random and failing exit, $mode ($REC)"
    else
        fail "replay diverged $mode (rc=$rc, rec=$REC): $out"
    fi
}
check_replay "default"
check_replay "JIT off" EIGS_JIT_OFF=1
check_replay "strict" EIGS_REPLAY_STRICT=1

# The JSON report must round-trip a literal tab without shell quoting.
JSON_DIR="$WORK/"$'trace\tfiles'
mkdir "$JSON_DIR" || exit 1
echo 'set_exit_code of 1' > "$WORK/test_exit.eigs"
REPORT=$(TMPDIR="$JSON_DIR" "$EIGS" --test --trace-on-fail --json "$WORK/test_exit.eigs" 2>&1); rc=$?
if clean_exit 1 "$rc" "$REPORT" && python3 -c '
import json, pathlib, sys
row, = json.load(sys.stdin)["results"]
tape = pathlib.Path(row["tape"])
sys.exit(0 if tape.parent == pathlib.Path(sys.argv[1]) and tape.is_file() else 1)
' "$JSON_DIR" <<< "$REPORT"; then
    pass "JSON report names the tape in TMPDIR"
else
    fail "invalid JSON tape path (rc=$rc): $REPORT"
fi

# A passing test discards its tape and prints no replay line.
cat > "$WORK/test_ok.eigs" <<'EIGS'
print of "ok"
EIGS
mkdir "$WORK/passing" || exit 1
OUT2=$(TMPDIR="$WORK/passing" "$EIGS" --test --trace-on-fail "$WORK/test_ok.eigs" 2>&1); rc=$?
leftovers=("$WORK/passing"/eigen_*)
if clean_exit 0 "$rc" "$OUT2" && [[ "$OUT2" != *"replay: EIGS_REPLAY="* && ! -e "${leftovers[0]}" ]]; then
    pass "passing test discards its tape"
else
    fail "passing test tape (rc=$rc): $OUT2"
fi

MISSING="$WORK/no such folder"
ERR=$(LC_ALL=C TMPDIR="$MISSING" "$EIGS" --test --trace-on-fail "$WORK/test_ok.eigs" 2>&1); rc=$?
if clean_exit 1 "$rc" "$ERR" && [[ "$ERR" == *"mktemp: "* && "$ERR" == *"$MISSING"* &&
   "$ERR" == *"No such file or directory"* && "$ERR" != *"replay: EIGS_REPLAY="* ]]; then
    pass "trace-on-fail reports why it could not create the tape"
else
    fail "trace-on-fail creation error (rc=$rc): $ERR"
fi

echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
