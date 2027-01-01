#!/bin/bash
# Replay tape tests for the eigenscript binary (Item 1: parse_value
# containers). Records a tape under EIGS_TRACE, then re-runs the script
# under EIGS_REPLAY with the underlying nondet source mutated — replayed
# output must match the recording.
#
# Run directly or from run_all_tests.sh. Prints a summary line:
#   REPLAY: N passed, M failed
# Exit code: 0 if all pass, 1 if any fail.

set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/.." && pwd)/src"
EIGS="$SRC_DIR/eigenscript"

PASS=0
FAIL=0
TMPDIR=$(mktemp -d -t eigs_replay.XXXXXX)
trap 'rm -rf "$TMPDIR"' EXIT

ok()   { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1${2:+ ($2)}"; FAIL=$((FAIL+1)); }

if [ ! -x "$EIGS" ]; then
    echo "  FAIL: eigenscript binary not found at $EIGS"
    echo "REPLAY: 0 passed, 1 failed"
    exit 1
fi

# ---- List replay (read_bytes returns VAL_LIST of nums) ----
INPUT="$TMPDIR/in.bin"
printf 'ABC' > "$INPUT"

cat > "$TMPDIR/p_list.eigs" <<EOF
print of (read_bytes of "$INPUT")
EOF

TAPE_L="$TMPDIR/list.tape"
REC_L=$(EIGS_TRACE="$TAPE_L" "$EIGS" "$TMPDIR/p_list.eigs" 2>&1)

# Mutate the underlying source — replay must still return the recorded list.
printf 'XYZ' > "$INPUT"
REP_L=$(EIGS_REPLAY="$TAPE_L" "$EIGS" "$TMPDIR/p_list.eigs" 2>&1)

if [ "$REC_L" = "[65, 66, 67]" ] && [ "$REP_L" = "[65, 66, 67]" ]; then
    ok "list replay: read_bytes returns recorded list under EIGS_REPLAY"
else
    fail "list replay" "rec='$REC_L' rep='$REP_L'"
fi

# ---- Buffer replay (read_bytes_buf returns VAL_BUFFER) ----
printf '\x01\x02\x03' > "$INPUT"

cat > "$TMPDIR/p_buf.eigs" <<EOF
b is read_bytes_buf of "$INPUT"
print of b[0]
print of b[1]
print of b[2]
EOF

TAPE_B="$TMPDIR/buf.tape"
REC_B=$(EIGS_TRACE="$TAPE_B" "$EIGS" "$TMPDIR/p_buf.eigs" 2>&1)

printf '\xff\xfe\xfd' > "$INPUT"
REP_B=$(EIGS_REPLAY="$TAPE_B" "$EIGS" "$TMPDIR/p_buf.eigs" 2>&1)

EXPECTED_B=$'1.0\n2.0\n3.0'
if [ "$REC_B" = "$EXPECTED_B" ] && [ "$REP_B" = "$EXPECTED_B" ]; then
    ok "buffer replay: read_bytes_buf restored as VAL_BUFFER (b[…] disambiguator)"
else
    fail "buffer replay" "rec='$REC_B' rep='$REP_B'"
fi

# ---- #1816: every unbounded core answer crosses the old 64 KiB limit ----
# These are deliberately real traced calls, rather than handcrafted tapes.
# Besides byte-identical stdout, each case requires a C continuation record.
large_replay() {
    name=$1; program=$2; tape="$TMPDIR/large-$name.tape"
    EIGS_TRACE="$tape" "$EIGS" "$program" >"$TMPDIR/large-$name.rec" 2>"$TMPDIR/large-$name.rec.err"
    rec_rc=$?
    EIGS_REPLAY="$tape" "$EIGS" "$program" >"$TMPDIR/large-$name.rep" 2>"$TMPDIR/large-$name.rep.err"
    rep_rc=$?
    if [ "$rec_rc" -eq 0 ] && [ "$rep_rc" -eq 0 ] \
       && cmp -s "$TMPDIR/large-$name.rec" "$TMPDIR/large-$name.rep" \
       && grep -q '^C [0-9][0-9]* ' "$tape"; then
        ok "$name: answer over 64 KiB replays byte-identically"
    else
        fail "$name large replay" "record=$rec_rc replay=$rep_rc"
    fi
}

dd if=/dev/zero bs=20000 count=1 2>/dev/null | tr '\000' '\377' >"$TMPDIR/large.bin"
dd if=/dev/zero bs=70000 count=1 2>/dev/null | tr '\000' 'x' >"$TMPDIR/large.txt"
cat >"$TMPDIR/large-read_bytes.eigs" <<EOF
print of (read_bytes of "$TMPDIR/large.bin")
EOF
large_replay read_bytes "$TMPDIR/large-read_bytes.eigs"
cat >"$TMPDIR/large-read_bytes_buf.eigs" <<EOF
print of (read_bytes_buf of "$TMPDIR/large.bin")
EOF
large_replay read_bytes_buf "$TMPDIR/large-read_bytes_buf.eigs"
cat >"$TMPDIR/large-read_text.eigs" <<EOF
print of (read_text of "$TMPDIR/large.txt")
EOF
large_replay read_text "$TMPDIR/large-read_text.eigs"
cat >"$TMPDIR/large-random_normal.eigs" <<'EOF'
print of (random_normal of [4410, 1.0])
EOF
large_replay random_normal "$TMPDIR/large-random_normal.eigs"

# Losing any continuation must be a loud refusal, not a parseable prefix or a
# fallback to fresh randomness.  Remove the final C while retaining later
# ordinary records, so the reader encounters the wrong next record.
awk 'BEGIN { dropped=0 } /^C / && !dropped { dropped=1; next } { print }' \
    "$TMPDIR/large-random_normal.tape" >"$TMPDIR/large-truncated.tape"
EIGS_REPLAY="$TMPDIR/large-truncated.tape" "$EIGS" \
    "$TMPDIR/large-random_normal.eigs" >/dev/null 2>"$TMPDIR/large-truncated.err"
truncated_rc=$?
if [ "$truncated_rc" -eq 3 ] && grep -q 'refusing to replay' "$TMPDIR/large-truncated.err"; then
    ok "truncated continuation: malformed tape refuses loudly with exit 3"
else
    fail "truncated continuation refusal" "rc=$truncated_rc"
fi

cat >"$TMPDIR/large-read_line.eigs" <<'EOF'
print of (read_line of null)
EOF
EIGS_TRACE="$TMPDIR/large-read_line.tape" "$EIGS" "$TMPDIR/large-read_line.eigs" \
    <"$TMPDIR/large.txt" >"$TMPDIR/large-read_line.rec"
printf 'changed\n' | EIGS_REPLAY="$TMPDIR/large-read_line.tape" \
    "$EIGS" "$TMPDIR/large-read_line.eigs" >"$TMPDIR/large-read_line.rep"
if cmp -s "$TMPDIR/large-read_line.rec" "$TMPDIR/large-read_line.rep" \
   && grep -q '^C [0-9][0-9]* ' "$TMPDIR/large-read_line.tape"; then
    ok "read_line: answer over 64 KiB replays byte-identically"
else
    fail "read_line large replay"
fi

cat >"$TMPDIR/large-env_get.eigs" <<'EOF'
print of (env_get of "EIGS_LARGE_VALUE")
EOF
EIGS_LARGE_VALUE=$(cat "$TMPDIR/large.txt"); export EIGS_LARGE_VALUE
large_replay env_get "$TMPDIR/large-env_get.eigs"
unset EIGS_LARGE_VALUE

mkdir "$TMPDIR/large-dir"
i=0
while [ "$i" -lt 400 ]; do
    leaf=$(printf '%04d_%0175d' "$i" 0)
    : >"$TMPDIR/large-dir/$leaf"
    i=$((i+1))
done
cat >"$TMPDIR/large-ls.eigs" <<EOF
print of (ls of "$TMPDIR/large-dir")
EOF
large_replay ls "$TMPDIR/large-ls.eigs"

cat >"$TMPDIR/large-args.eigs" <<'EOF'
print of (args of null)
EOF
set --
i=0
arg=$(printf '%0100d' 0)
while [ "$i" -lt 800 ]; do set -- "$@" "$arg"; i=$((i+1)); done
EIGS_TRACE="$TMPDIR/large-args.tape" "$EIGS" "$TMPDIR/large-args.eigs" "$@" >"$TMPDIR/large-args.rec"
EIGS_REPLAY="$TMPDIR/large-args.tape" "$EIGS" "$TMPDIR/large-args.eigs" changed >"$TMPDIR/large-args.rep"
if cmp -s "$TMPDIR/large-args.rec" "$TMPDIR/large-args.rep" \
   && grep -q '^C [0-9][0-9]* ' "$TMPDIR/large-args.tape"; then
    ok "args: answer over 64 KiB replays byte-identically"
else
    fail "args large replay"
fi

# ---- #411: every tape opens with a version header ----
# Handcrafted tapes below reuse the real header off the recorded tape, so
# they stay valid when the format or runtime version bumps.
VHDR=$(head -1 "$TAPE_L")
if echo "$VHDR" | grep -Eq '^V [0-9][0-9]* .'; then
    ok "version header: recorded tape starts with 'V <format> <runtime>'"
else
    fail "version header" "first line='$VHDR'"
fi

# ---- Dict replay (handcrafted tape — no nondet builtin returns dicts) ----
# The record must be a kind its builtin can return (#1637: k_tape_kinds in
# src/trace.c). No core taped builtin returns a dict, so the dict rides inside
# `ls`'s list.
cat > "$TMPDIR/p_dict.eigs" <<'EOF'
v is ls of "."
print of v[0]
EOF

cat > "$TMPDIR/dict.tape" <<EOF
$VHDR
B 0 1 1 0 root -
N 0 ls=[{"a": 1, "b": "two", "c": null}]
E
EOF

REP_D=$(EIGS_REPLAY="$TMPDIR/dict.tape" "$EIGS" "$TMPDIR/p_dict.eigs" 2>/dev/null)

if [ "$REP_D" = '{"a": 1, "b": "two", "c": null}' ]; then
    ok "dict replay: handcrafted N record materializes as VAL_DICT"
else
    fail "dict replay" "out='$REP_D'"
fi

# ---- Nested replay (list containing dict and buffer) ----
cat > "$TMPDIR/p_nested.eigs" <<'EOF'
v is ls of "."
print of v[0]
print of v[1]["k"]
print of v[2][1]
EOF

# Outer list: [{"k": 42}, {"k": "ok"}, b[10, 20, 30]]
cat > "$TMPDIR/nested.tape" <<EOF
$VHDR
B 0 1 1 0 root -
N 0 ls=[{"k": 42}, {"k": "ok"}, b[10, 20, 30]]
E
EOF

REP_N=$(EIGS_REPLAY="$TMPDIR/nested.tape" "$EIGS" "$TMPDIR/p_nested.eigs" 2>/dev/null)
EXPECTED_N=$'{"k": 42}\nok\n20.0'

if [ "$REP_N" = "$EXPECTED_N" ]; then
    ok "nested replay: list[dict, dict, buffer] round-trip"
else
    fail "nested replay" "out='$REP_N' expected='$EXPECTED_N'"
fi

# ---- Strict mode: name mismatch is fatal (exit 3) ----
cat > "$TMPDIR/p_strict.eigs" <<'EOF'
r is random of null
print of r
EOF

cat > "$TMPDIR/strict.tape" <<EOF
$VHDR
B 0 1 1 0 root -
N 0 monotonic_ns=12345
E
EOF

# Lenient (default): warns on stderr, uses the recorded value anyway.
LEN_OUT=$(EIGS_REPLAY="$TMPDIR/strict.tape" "$EIGS" "$TMPDIR/p_strict.eigs" 2>/dev/null)
if [ "$LEN_OUT" = "12345" ]; then
    ok "lenient replay: mismatched name still serves recorded value"
else
    fail "lenient replay" "out='$LEN_OUT' expected='12345'"
fi

# Strict: same tape aborts with exit 3 and a diagnostic.
STRICT_ERR=$(EIGS_REPLAY="$TMPDIR/strict.tape" EIGS_REPLAY_STRICT=1 "$EIGS" "$TMPDIR/p_strict.eigs" 2>&1 >/dev/null)
STRICT_RC=$?
if [ "$STRICT_RC" = "3" ] && echo "$STRICT_ERR" | grep -q "replay name mismatch"; then
    ok "strict replay: name mismatch aborts with exit 3"
else
    fail "strict replay" "rc=$STRICT_RC err='$STRICT_ERR'"
fi

# ---- Non-replayable boundary (#148): execution/concurrency builtins ----
# Each builtin below must refuse to run under EIGS_REPLAY and
# raise a catchable runtime error rather than silently re-executing real
# side effects against a tape that has no host-side causal structure.
# #1072: the boundary check runs AFTER argument validation now (a wrong-typed
# call must be the same error in both modes), so every probe passes a
# WELL-FORMED argument; `[["true"]]` passes the command list as one argument.
cat > "$TMPDIR/p_block.eigs" <<'EOF'
caught is 0
try:
    r is exec_capture of [["true"]]
catch e:
    caught is caught + 1
ch is channel of null
try:
    r is recv of ch
catch e:
    caught is caught + 1
try:
    r is try_recv of ch
catch e:
    caught is caught + 1
try:
    r is recv_timeout of [ch, 1]
catch e:
    caught is caught + 1
print of caught
EOF

# Empty session so replay is enabled but every builtin's TAKE returns 0 —
# the replay_blocks guard fires before TAKE on these builtins, so no record
# is consumed. The script just counts how many calls raised.
printf '%s\n' "$VHDR" E > "$TMPDIR/block.tape"
BLOCK_OUT=$(EIGS_REPLAY="$TMPDIR/block.tape" "$EIGS" "$TMPDIR/p_block.eigs" 2>/dev/null)
if [ "$BLOCK_OUT" = "4" ]; then
    ok "replay-block: all 4 exec/channel builtins refuse under EIGS_REPLAY (#148)"
else
    fail "replay-block" "caught=$BLOCK_OUT (expected 4)"
fi

# And the error text identifies the boundary so the user can find docs/reference/TRACE.md.
cat > "$TMPDIR/p_block_msg.eigs" <<'EOF'
try:
    r is exec_capture of [["true"]]
catch e:
    print of e
EOF
BLOCK_MSG=$(EIGS_REPLAY="$TMPDIR/block.tape" "$EIGS" "$TMPDIR/p_block_msg.eigs" 2>/dev/null)
if echo "$BLOCK_MSG" | grep -q "not replayable under EIGS_REPLAY" \
   && echo "$BLOCK_MSG" | grep -q "subprocess/concurrency"; then
    ok "replay-block: error text names the replay boundary"
else
    fail "replay-block message" "out='$BLOCK_MSG'"
fi

# Malformed exec_capture arguments must be rejected before the replay
# boundary. A live and replay run should report the same argument errors.
cat > "$TMPDIR/p_block_bad.eigs" <<'EOF'
try:
    r is exec_capture of ["true", 7]
catch e:
    print of ["wrong", e.kind, e.message]
try:
    r is exec_capture of ["true", "a\0b"]
catch e:
    print of ["nul", e.kind, e.message]
EOF
BAD_LIVE=$($EIGS "$TMPDIR/p_block_bad.eigs" 2>/dev/null)
printf '%s\n' "$VHDR" E > "$TMPDIR/block-bad.tape"
BAD_REPLAY=$(EIGS_REPLAY="$TMPDIR/block-bad.tape" "$EIGS" "$TMPDIR/p_block_bad.eigs" 2>/dev/null)
if [ "$BAD_LIVE" = "$BAD_REPLAY" ] \
   && echo "$BAD_LIVE" | grep -q '^\["wrong", "type_mismatch"' \
   && echo "$BAD_LIVE" | grep -q '^\["nul", "value"'; then
    ok "replay-block: malformed argv errors precede the boundary"
else
    fail "replay-block malformed argv" "live='$BAD_LIVE' replay='$BAD_REPLAY'"
fi

# ---- #1464: mktemp is a filesystem replay boundary ----
# First pin the ordinary lifecycle with the issue's tiny mktemp/print/remove_file
# shape: a fresh path exists, remove_file succeeds, and the path is gone afterwards.
cat > "$TMPDIR/p_mktemp_live.eigs" <<'EOF'
p is mktemp of null
print of p
print of (file_exists of p)
print of (remove_file of p)
print of (file_exists of p)
EOF
MKT_LIVE=$("$EIGS" "$TMPDIR/p_mktemp_live.eigs" 2>&1); MKT_LIVE_RC=$?
MKT_PATH=$(printf '%s\n' "$MKT_LIVE" | sed -n '1p')
MKT_STATE=$(printf '%s\n' "$MKT_LIVE" | sed -n '2,4p')
if [ "$MKT_LIVE_RC" -eq 0 ] && [ "$MKT_STATE" = $'true\ntrue\nfalse' ] \
   && [ ! -e "$MKT_PATH" ]; then
    ok "mktemp ordinary lifecycle: create, print, and remove_file"
else
    fail "mktemp ordinary lifecycle" "rc=$MKT_LIVE_RC out='$MKT_LIVE'"
    case "$MKT_PATH" in /tmp/eigen_??????) rm -f "$MKT_PATH" ;; esac
fi

# An empty session is sufficient: mktemp has no tape encoding. Pin the
# exact strict refusal. Successful calibration paths remove their own file;
# no global /tmp population is sampled (other processes may create files).
# The pre-creation guarantee is the guard's source ordering before mkstemp.
cat > "$TMPDIR/p_mktemp_replay.eigs" <<'EOF'
p is mktemp of null
print of p
removed is remove_file of p
EOF
MKT_REPLAY=$(EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$TMPDIR/block.tape" \
    "$EIGS" "$TMPDIR/p_mktemp_replay.eigs" 2>&1); MKT_REPLAY_RC=$?
MKT_EXPECT=$(cat <<EOF
Error $TMPDIR/p_mktemp_replay.eigs:1: mktemp: not replayable under EIGS_REPLAY (filesystem boundary; see docs/reference/TRACE.md)
     1 | p is mktemp of null
       |             ^
  at <module> ($TMPDIR/p_mktemp_replay.eigs:1)
EOF
)
if [ "$MKT_REPLAY_RC" -eq 1 ] && [ "$MKT_REPLAY" = "$MKT_EXPECT" ]; then
    ok "mktemp strict replay: exact boundary refusal"
else
    fail "mktemp strict replay" "rc=$MKT_REPLAY_RC out='$MKT_REPLAY'"
fi

# The boundary is a catchable io error in either replay mode. A catch must
# leave ordinary subsequent execution usable; a successful mutant cleans up.
cat > "$TMPDIR/p_mktemp_caught.eigs" <<'EOF'
caught_kind is ""
caught_message is ""
try:
    p is mktemp of null
    removed is remove_file of p
catch e:
    caught_kind is e.kind
    caught_message is e.message
print of caught_kind
print of caught_message
print of 7
EOF
MKT_CAUGHT_EXPECT=$'io\nmktemp: not replayable under EIGS_REPLAY (filesystem boundary; see docs/reference/TRACE.md)\n7'
for mkt_strict in 0 1; do
    MKT_CAUGHT=$(EIGS_REPLAY_STRICT="$mkt_strict" EIGS_REPLAY="$TMPDIR/block.tape" \
        "$EIGS" "$TMPDIR/p_mktemp_caught.eigs" 2>&1); MKT_CAUGHT_RC=$?
    if [ "$MKT_CAUGHT_RC" -eq 0 ] && [ "$MKT_CAUGHT" = "$MKT_CAUGHT_EXPECT" ]; then
        ok "mktemp catchable io and continuation (strict=$mkt_strict)"
    else
        fail "mktemp catchable io (strict=$mkt_strict)" "rc=$MKT_CAUGHT_RC out='$MKT_CAUGHT'"
    fi
done

# ---- #411: version-and-reject — every mismatch class refuses loudly ----
# Control first: the untampered tape must still replay (proves the checks
# below fail because of the tamper, not a broken fixture), on both tiers.
printf 'ABC' > "$INPUT"
GOOD=$(EIGS_TRACE="$TMPDIR/v.tape" "$EIGS" "$TMPDIR/p_list.eigs" 2>&1)
printf 'XYZ' > "$INPUT"
CTRL=$(EIGS_REPLAY="$TMPDIR/v.tape" "$EIGS" "$TMPDIR/p_list.eigs" 2>/dev/null)
CTRL_JOFF=$(EIGS_JIT_OFF=1 EIGS_REPLAY="$TMPDIR/v.tape" "$EIGS" "$TMPDIR/p_list.eigs" 2>/dev/null)
if [ "$CTRL" = "$GOOD" ] && [ "$CTRL_JOFF" = "$GOOD" ]; then
    ok "version control: untampered tape replays, JIT on and off"
else
    fail "version control" "rec='$GOOD' rep='$CTRL' rep_joff='$CTRL_JOFF'"
fi

refuse_case() {  # $1 label  $2 tape  $3 expected-stderr-substring
    local err rc out
    out=$(EIGS_REPLAY="$2" "$EIGS" "$TMPDIR/p_list.eigs" 2>"$TMPDIR/v.err")
    rc=$?
    err=$(cat "$TMPDIR/v.err")
    if [ "$rc" = "3" ] && [ -z "$out" ] && echo "$err" | grep -q "$3"; then
        ok "version refuse: $1 aborts with exit 3"
    else
        fail "version refuse: $1" "rc=$rc out='$out' err='$err'"
    fi
}

# Force keys only through the replay reader. No program-visible override.
check_dict_order() (
    set -e
    cat > "$TMPDIR/order.eigs" <<'EOF'
d is {"z": 1, "a": 2}
for i in range of 100:
    dict_set of [d, str of i, i]
dict_remove of [d, "a"]
dict_set of [d, "a", 3]
for k in (keys of d):
    print of [k, d[k]]
print of (keys of d)
print of d
print of (json_encode of d)
print of (str of d)
EOF
    "$EIGS" --lint --json "$TMPDIR/order.eigs" > "$TMPDIR/order.lint"
    unset EIGS_JIT_OFF
    "$EIGS" "$TMPDIR/order.eigs" > "$TMPDIR/live"
    test -s "$TMPDIR/live"
    for tier in default off; do
        if [ "$tier" = off ]; then export EIGS_JIT_OFF=1; fi
        "$EIGS" "$TMPDIR/order.eigs" > "$TMPDIR/out"
        cmp "$TMPDIR/live" "$TMPDIR/out"
        EIGS_TRACE="$TMPDIR/order.$tier" "$EIGS" "$TMPDIR/order.eigs" > "$TMPDIR/out"
        cmp "$TMPDIR/live" "$TMPDIR/out"
        for seed in original 0123456789abcdef0123456789abcdef fedcba9876543210fedcba9876543210; do
            if [ "$seed" = original ]; then
                cp "$TMPDIR/order.$tier" "$TMPDIR/forced"
            else
                sed "1s/ [0-9a-f]*$/ $seed/" "$TMPDIR/order.$tier" > "$TMPDIR/forced"
            fi
            EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$TMPDIR/forced" "$EIGS" "$TMPDIR/order.eigs" > "$TMPDIR/out"
            cmp "$TMPDIR/live" "$TMPDIR/out"
            EIGS_TRACE="$TMPDIR/again" EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$TMPDIR/forced" \
                "$EIGS" "$TMPDIR/order.eigs" > "$TMPDIR/out"
            cmp "$TMPDIR/forced" "$TMPDIR/again"
        done
    done
    if cmp -s "$TMPDIR/order.default" "$TMPDIR/order.off"; then exit 1; fi
)
check_dict_order
if [ "$?" -eq 0 ]; then ok "dict order across seeds and tiers"; else fail "dict order across seeds and tiers"; fi
sed '1s/ [^ ]*$//' "$TMPDIR/v.tape" > "$TMPDIR/no-key.tape"
refuse_case "missing dictionary seed" "$TMPDIR/no-key.tape" "dictionary seed"
sed '1s/ [^ ]*$/ invalid/' "$TMPDIR/v.tape" > "$TMPDIR/bad-key.tape"
refuse_case "invalid dictionary seed" "$TMPDIR/bad-key.tape" "dictionary seed"
# Only dict storage and tape plumbing may name private hash state.
if grep -En 'bucket_key|bucket_hash|dict_probe_hash|dict_hash_(snapshot|replay|parse)|process_key|replay_key' \
    "$SRC_DIR"/*.[ch] | grep -Ev '/(eigenscript\.[ch]|dict_hash\.h|trace\.c|tape_read\.c):'; then
    fail "private dictionary hash state escaped"
else
    ok "no builtin, observer or debug tool references the private hash state"
fi

# Format-version mismatch.
sed '1s/^V [0-9]*/V 999/' "$TMPDIR/v.tape" > "$TMPDIR/v_fmt.tape"
refuse_case "format mismatch" "$TMPDIR/v_fmt.tape" "tape format v999"

# Runtime-version mismatch.
sed '1s/^\(V [0-9]*\) .*/\1 0.0.0-elsewhere/' "$TMPDIR/v.tape" > "$TMPDIR/v_run.tape"
refuse_case "runtime mismatch" "$TMPDIR/v_run.tape" "recorded on EigenScript 0.0.0-elsewhere"

# Headerless (pre-#411 tape shape).
sed '1d' "$TMPDIR/v.tape" > "$TMPDIR/v_none.tape"
refuse_case "missing header" "$TMPDIR/v_none.tape" "no version header"

# Empty file is not a tape.
: > "$TMPDIR/v_empty.tape"
refuse_case "empty tape" "$TMPDIR/v_empty.tape" "empty replay tape"

# Unopenable EIGS_REPLAY path (the most common operator error) is fatal too —
# a warn-and-run-live would be the same silent divergence as a bad header.
refuse_case "unopenable path" "$TMPDIR/does_not_exist.tape" "cannot open EIGS_REPLAY"

# Torn mid-stream session header (concatenated-journal corruption): a bare
# 'V' line must refuse loudly, not slip through the record filter.
# (head/tail, not `sed 2i` — BSD sed rejects the GNU one-liner form.)
{ head -1 "$TMPDIR/v.tape"; echo "V"; tail -n +2 "$TMPDIR/v.tape"; } > "$TMPDIR/v_torn.tape"
refuse_case "torn mid-stream header" "$TMPDIR/v_torn.tape" "malformed tape version header"

# A stale EIGS_REPLAY must not take down pure queries: --version/--help are
# handled before trace_init, so they succeed even with a refusable tape set.
VOUT=$(EIGS_REPLAY="$TMPDIR/v_none.tape" "$EIGS" --version 2>/dev/null); VRC=$?
if [ "$VRC" = "0" ] && [ -n "$VOUT" ]; then
    ok "stale EIGS_REPLAY: --version still works (exit 0)"
else
    fail "stale EIGS_REPLAY --version" "rc=$VRC out='$VOUT'"
fi

# ---- #471: args (argv) is a taped nondeterminism source ----
# Record the tape under one argv, then replay the SAME script under a
# DIFFERENT argv. The recorded args must win — a program that branches on
# args would otherwise silently diverge on replay (the closed-world hole).
cat > "$TMPDIR/p_args.eigs" <<'EOF'
print of (args of null)
EOF

TAPE_A="$TMPDIR/args.tape"
REC_A=$(EIGS_TRACE="$TAPE_A" "$EIGS" "$TMPDIR/p_args.eigs" A B 2>&1)
# Live (no replay) under the mutated argv — proves the tape actually overrides.
LIVE_A=$(EIGS_TRACE=/dev/null "$EIGS" "$TMPDIR/p_args.eigs" X Y Z 2>&1)
REP_A=$(EIGS_REPLAY="$TAPE_A" "$EIGS" "$TMPDIR/p_args.eigs" X Y Z 2>&1)

if [ "$REC_A" = '["A", "B"]' ] && [ "$REP_A" = '["A", "B"]' ] && [ "$LIVE_A" = '["X", "Y", "Z"]' ]; then
    ok "args replay: recorded argv wins under EIGS_REPLAY with a mutated argv"
else
    fail "args replay" "rec='$REC_A' live='$LIVE_A' rep='$REP_A'"
fi

# ---- #576: is_dir is a taped nondeterminism source ----
# Record with the directory present, DELETE it, replay — the recorded
# answer must win (a live stat would now say 0).
cat > "$TMPDIR/p_isdir.eigs" <<EOF
print of (is_dir of "$TMPDIR/probe_dir")
EOF

mkdir -p "$TMPDIR/probe_dir"
TAPE_D="$TMPDIR/isdir.tape"
REC_ID=$(EIGS_TRACE="$TAPE_D" "$EIGS" "$TMPDIR/p_isdir.eigs" 2>&1)
rmdir "$TMPDIR/probe_dir"
REP_ID=$(EIGS_REPLAY="$TAPE_D" "$EIGS" "$TMPDIR/p_isdir.eigs" 2>&1)

if [ "$REC_ID" = "true" ] && [ "$REP_ID" = "true" ]; then
    ok "is_dir replay: recorded answer wins after the directory is deleted"
else
    fail "is_dir replay" "rec='$REC_ID' rep='$REP_ID'"
fi

# ---- #1058: is_file is taped the same way (record with the file present,
# delete it, replay -- the recorded 1 must win over a live stat's 0).
cat > "$TMPDIR/p_isfile.eigs" <<EOF
print of (is_file of "$TMPDIR/probe_file")
EOF
: > "$TMPDIR/probe_file"
TAPE_F="$TMPDIR/isfile.tape"
REC_IF=$(EIGS_TRACE="$TAPE_F" "$EIGS" "$TMPDIR/p_isfile.eigs" 2>&1)
rm -f "$TMPDIR/probe_file"
REP_IF=$(EIGS_REPLAY="$TAPE_F" "$EIGS" "$TMPDIR/p_isfile.eigs" 2>&1)
LIVE_IF=$("$EIGS" "$TMPDIR/p_isfile.eigs" 2>&1)
if [ "$REC_IF" = "true" ] && [ "$REP_IF" = "true" ] && [ "$LIVE_IF" = "false" ]; then
    ok "is_file replay: recorded answer wins after the file is deleted (live says 0)"
else
    fail "is_file replay" "rec='$REC_IF' rep='$REP_IF' live='$LIVE_IF'"
fi

# ---- #585: file_exists / ls / mkdir / getcwd are taped nondeterminism ----
# Each records with the filesystem in one state, mutates it, then replays;
# the recorded answer must win (a live probe would now disagree). mkdir also
# asserts the write side effect does NOT re-run on replay.

# file_exists: record present, delete, replay must still say 1.
mkdir -p "$TMPDIR/fe585"
touch "$TMPDIR/fe585/probe"
cat > "$TMPDIR/p_fe.eigs" <<EOF
print of (file_exists of "$TMPDIR/fe585/probe")
EOF
FE_REC=$(EIGS_TRACE="$TMPDIR/fe.tape" "$EIGS" "$TMPDIR/p_fe.eigs" 2>&1)
rm -f "$TMPDIR/fe585/probe"
FE_REP=$(EIGS_REPLAY="$TMPDIR/fe.tape" "$EIGS" "$TMPDIR/p_fe.eigs" 2>&1)
if [ "$FE_REC" = "true" ] && [ "$FE_REP" = "true" ]; then
    ok "file_exists replay: recorded 1 wins after the file is deleted (#585)"
else
    fail "file_exists replay (#585)" "rec='$FE_REC' rep='$FE_REP'"
fi

# ls: record two entries, delete them, replay must serve the sorted listing.
mkdir -p "$TMPDIR/ls585"
touch "$TMPDIR/ls585/b" "$TMPDIR/ls585/a"
cat > "$TMPDIR/p_ls.eigs" <<EOF
print of (ls of "$TMPDIR/ls585")
EOF
LS_REC=$(EIGS_TRACE="$TMPDIR/ls.tape" "$EIGS" "$TMPDIR/p_ls.eigs" 2>&1)
rm -f "$TMPDIR/ls585/a" "$TMPDIR/ls585/b"
LS_REP=$(EIGS_REPLAY="$TMPDIR/ls.tape" "$EIGS" "$TMPDIR/p_ls.eigs" 2>&1)
if [ "$LS_REC" = '["a", "b"]' ] && [ "$LS_REP" = '["a", "b"]' ]; then
    ok "ls replay: recorded sorted listing wins after the entries are deleted (#585, #1407)"
else
    fail "ls replay (#585)" "rec='$LS_REC' rep='$LS_REP'"
fi

# mkdir: record success, remove the dir, replay must serve 1 AND not re-create it.
cat > "$TMPDIR/p_mk.eigs" <<EOF
print of (mkdir of "$TMPDIR/mk585/sub")
EOF
MK_REC=$(EIGS_TRACE="$TMPDIR/mk.tape" "$EIGS" "$TMPDIR/p_mk.eigs" 2>&1)
rm -rf "$TMPDIR/mk585"
MK_REP=$(EIGS_REPLAY="$TMPDIR/mk.tape" "$EIGS" "$TMPDIR/p_mk.eigs" 2>&1)
if [ "$MK_REC" = "true" ] && [ "$MK_REP" = "true" ] && [ ! -d "$TMPDIR/mk585/sub" ]; then
    ok "mkdir replay: serves recorded bit, does NOT re-create the directory (#585)"
else
    fail "mkdir replay (#585)" "rec='$MK_REC' rep='$MK_REP' recreated=$([ -d "$TMPDIR/mk585/sub" ] && echo yes || echo no)"
fi

# getcwd: record in one directory, replay from another, recorded path must win.
cat > "$TMPDIR/p_cwd.eigs" <<'EOF'
print of (getcwd of null)
EOF
mkdir -p "$TMPDIR/cwd585"
CWD_REC=$(cd "$TMPDIR/cwd585" && EIGS_TRACE="$TMPDIR/cwd.tape" "$EIGS" "$TMPDIR/p_cwd.eigs" 2>&1)
CWD_REP=$(cd / && EIGS_REPLAY="$TMPDIR/cwd.tape" "$EIGS" "$TMPDIR/p_cwd.eigs" 2>&1)
if [ -n "$CWD_REC" ] && [ "$CWD_REC" = "$CWD_REP" ]; then
    ok "getcwd replay: recorded cwd wins when replayed from a different directory (#585)"
else
    fail "getcwd replay (#585)" "rec='$CWD_REC' rep='$CWD_REP'"
fi

# ---- #683: clock_unix is a taped nondeterminism source ----
# Record a wall-clock read, then replay a full second later: the recorded
# epoch must win byte-for-byte (a live read would return a later time).
cat > "$TMPDIR/p_clock.eigs" <<'EOF'
print of (clock_unix of null)
EOF

TAPE_CU="$TMPDIR/clock.tape"
REC_CU=$(EIGS_TRACE="$TAPE_CU" "$EIGS" "$TMPDIR/p_clock.eigs" 2>&1)
sleep 1
REP_CU=$(EIGS_REPLAY="$TAPE_CU" "$EIGS" "$TMPDIR/p_clock.eigs" 2>&1)

if [ -n "$REC_CU" ] && [ "$REC_CU" = "$REP_CU" ] && grep -q '^N [0-9][0-9]* clock_unix=' "$TAPE_CU"; then
    ok "clock_unix replay: recorded epoch wins on replay (#683)"
else
    fail "clock_unix replay" "rec='$REC_CU' rep='$REP_CU'"
fi

# ---- #579: audio capture is a taped nondeterminism source ----
# Gated: needs a gfx build AND a working capture device (the dummy SDL
# driver provides a silent one; the CI dev image has no libSDL2, so this
# skips there and runs wherever SDL exists). Record a capture session,
# then replay it with the SDL driver deliberately broken — the recorded
# device id and sample buffers must be served off the tape (replay must
# never open or read a real device).
cat > "$TMPDIR/p_cap_probe.eigs" <<'EOF'
print of (audio_capture_open of [44100, 1])
EOF
CAP_PROBE=$(SDL_AUDIODRIVER=dummy "$EIGS" "$TMPDIR/p_cap_probe.eigs" 2>&1)

if ! echo "$CAP_PROBE" | grep -q "undefined variable" \
   && [ "$(echo "$CAP_PROBE" | tail -1)" != "0" ]; then
    cat > "$TMPDIR/p_cap.eigs" <<'EOF'
dev is audio_capture_open of [44100, 1]
print of (dev != 0)
chunk is audio_capture_read of null
tries is 0
loop while (len of chunk) == 0 and tries < 80:
    gfx_delay of 25
    chunk is audio_capture_read of null
    tries is tries + 1
print of (len of chunk)
print of chunk[0]
audio_capture_close of null
print of (audio_capture_read of null)
EOF

    TAPE_C="$TMPDIR/cap.tape"
    REC_C=$(SDL_AUDIODRIVER=dummy EIGS_TRACE="$TAPE_C" "$EIGS" "$TMPDIR/p_cap.eigs" 2>&1)
    # Replay with a nonexistent SDL audio driver: a live open would fail
    # (and a live read would return null), so matching output proves the
    # values came from the tape, not the device.
    REP_C=$(SDL_AUDIODRIVER=doesnotexist EIGS_REPLAY="$TAPE_C" "$EIGS" "$TMPDIR/p_cap.eigs" 2>&1)
    REC_LEN=$(echo "$REC_C" | sed -n '2p')

    if [ "$REC_C" = "$REP_C" ] && [ "$(echo "$REC_C" | sed -n '1p')" = "true" ] \
       && [ "${REC_LEN:-0}" -gt 0 ] && grep -q '^N [0-9][0-9]* audio_capture_read=b\[' "$TAPE_C"; then
        ok "capture replay: recorded mic session replays without a device (#579)"
    else
        fail "capture replay" "rec='$REC_C' rep='$REP_C'"
    fi
else
    echo "  SKIP: capture replay (no gfx build / no capture device)"
fi

# The tape format and its defensive reader survive the observer-configuration
# setters removed in #1677. Keep these checks with the general replay contract.
cat > "$TMPDIR/p_tape_contract.eigs" <<'EOF'
x is 1
print of x
EOF
CONTRACT_TAPE="$TMPDIR/contract.tape"
EIGS_TRACE="$CONTRACT_TAPE" "$EIGS" "$TMPDIR/p_tape_contract.eigs" >/dev/null 2>&1
if head -1 "$CONTRACT_TAPE" | grep -q '^V 16 '; then
    ok "tapes written by this build stamp format v16"
else
    fail "format stamp" "$(head -1 "$CONTRACT_TAPE")"
fi

# A minimal old header is sufficient: version refusal precedes record parsing.
OLD_TAPE="$TMPDIR/old-v2.tape"
printf 'V 2 0.43.0\n' > "$OLD_TAPE"
echo q | "$EIGS" --step "$OLD_TAPE" "$TMPDIR/p_tape_contract.eigs" \
    >/dev/null 2>"$TMPDIR/old-step.err"
OLD_STEP_RC=$?
if [ "$OLD_STEP_RC" -eq 3 ] && grep -q 'tape format v2' "$TMPDIR/old-step.err"; then
    ok "a handcrafted pre-v3 tape is refused by --step with exit 3"
else
    fail "pre-v3 --step refusal" "rc=$OLD_STEP_RC $(cat "$TMPDIR/old-step.err")"
fi
EIGS_REPLAY="$OLD_TAPE" "$EIGS" "$TMPDIR/p_tape_contract.eigs" \
    >/dev/null 2>"$TMPDIR/old-replay.err"
OLD_REPLAY_RC=$?
if [ "$OLD_REPLAY_RC" -eq 3 ] && grep -q 'format v2' "$TMPDIR/old-replay.err"; then
    ok "a handcrafted pre-v3 tape is refused by EIGS_REPLAY with exit 3"
else
    fail "pre-v3 replay refusal" "rc=$OLD_REPLAY_RC $(cat "$TMPDIR/old-replay.err")"
fi

# Record and continuation controls come from the real recordings above.
grammar=$(python3 "$TESTS_DIR/test_trace_grammar.py" "$EIGS" "$TMPDIR" 2>&1)
grammar_rc=$?
if [ "$grammar_rc" -eq 0 ] && [ "$grammar" = "tape grammar: examined=116 failures=0" ]; then
    ok "$grammar"
else
    fail "tape grammar" "rc=$grammar_rc $grammar"
fi

# EigenStore's live file/handle family is an explicit replay boundary (#1242).
if bash "$TESTS_DIR/test_store_replay.sh" "$EIGS"; then
    PASS=$((PASS + 1))
else
    FAIL=$((FAIL + 1))
fi

# ---- #1885 final review: main's removed rm builtin stays removed ----
if ! grep -Eq 'builtin_rm|{"rm",[[:space:]]+TK_' "$SRC_DIR"/*.c \
   && ! grep -q '`rm`' "$SRC_DIR/../docs/reference/TRACE.md"; then
    ok "merge keeps main's rm deletion out of replay code and documentation"
else
    fail "removed rm merge resolution" "rm replay references remain"
fi

# A recognized marker is a consumed but unservable record. md5_file must not
# turn that result into permission to read the live path.
cat > "$TMPDIR/p_md5_marker.eigs" <<EOF
try:
    print of (md5_file of "$INPUT")
catch e:
    print of e
EOF
cat > "$TMPDIR/md5-marker.tape" <<EOF
$VHDR
B 0 1 1 0 root -
N 0 md5_file=<heap>
E
EOF
MD5_MARKER=$(EIGS_REPLAY="$TMPDIR/md5-marker.tape" "$EIGS" "$TMPDIR/p_md5_marker.eigs" 2>&1)
if echo "$MD5_MARKER" | grep -q 'md5_file: recorded result is not replayable'; then
    ok "md5_file refuses an unservable marker without a live fopen"
else
    fail "md5_file marker refusal" "out='$MD5_MARKER'"
fi

# import_warning is part of import's taped input sequence. It cannot be skipped
# when its value is a recognized marker, even if source records follow.
cat > "$TMPDIR/p_import_warning_marker.eigs" <<'EOF'
try:
    import marker_module
catch e:
    print of e
EOF
cat > "$TMPDIR/import-warning-marker.tape" <<EOF
$VHDR
B 0 1 1 0 root -
N 0 import_warning=<heap>
E
EOF
IMPORT_MARKER=$(EIGS_REPLAY="$TMPDIR/import-warning-marker.tape" "$EIGS" "$TMPDIR/p_import_warning_marker.eigs" 2>&1)
if echo "$IMPORT_MARKER" | grep -q 'import_warning: recorded result is not replayable'; then
    ok "import refuses an unservable import_warning marker"
else
    fail "import_warning marker refusal" "out='$IMPORT_MARKER'"
fi

# Both valid tensor verdict shapes describe an untaped payload, so both hit the
# identical generic I/O boundary rather than reviving the old cap verdict.
cat > "$TMPDIR/p_tensor_boundary.eigs" <<'EOF'
try:
    tensor_load of "missing.tensor"
catch e:
    print of e
EOF
for verdict in null '[999999,999999]'; do
    cat > "$TMPDIR/tensor-$verdict.tape" <<EOF
$VHDR
B 0 1 1 0 root -
N 0 tensor_load=$verdict
E
EOF
done
TENSOR_NULL=$(EIGS_REPLAY="$TMPDIR/tensor-null.tape" "$EIGS" "$TMPDIR/p_tensor_boundary.eigs" 2>&1)
TENSOR_CAP=$(EIGS_REPLAY="$TMPDIR/tensor-[999999,999999].tape" "$EIGS" "$TMPDIR/p_tensor_boundary.eigs" 2>&1)
if [ "$TENSOR_NULL" = "$TENSOR_CAP" ] \
   && echo "$TENSOR_NULL" | grep -q 'not replayable under EIGS_REPLAY' \
   && ! echo "$TENSOR_CAP" | grep -q 'limit' \
   && grep -q 'For every other structurally valid verdict, replay raises the' \
       "$SRC_DIR/../docs/reference/TRACE.md"; then
    ok "all structurally valid tensor verdicts raise the generic I/O boundary"
else
    fail "tensor verdict replay contract" "null='$TENSOR_NULL' cap='$TENSOR_CAP'"
fi

# ---- #3112: the tape is private, and the recorded program cannot read the
# live dictionary key from it ----
file_mode() {  # the permission string from ls, e.g. -rw------- (portable)
    ls -ln "$1" 2>/dev/null | cut -c1-10
}
cat > "$TMPDIR/p_mode.eigs" <<'EOF'
print of "ok"
EOF
for mask in 022 000; do
    rm -f "$TMPDIR/mode.tape"
    MODE_OUT=$(umask "$mask"; EIGS_TRACE="$TMPDIR/mode.tape" "$EIGS" "$TMPDIR/p_mode.eigs" 2>&1); MODE_RC=$?
    MODE=$(file_mode "$TMPDIR/mode.tape")
    if [ "$MODE_RC" = 0 ] && [ "$MODE_OUT" = ok ] && [ "$MODE" = -rw------- ]; then
        ok "tape created mode 0600 under umask $mask"
    else
        fail "tape mode under umask $mask" "rc=$MODE_RC mode=$MODE out=$MODE_OUT"
    fi
done
: > "$TMPDIR/mode.tape"; chmod 644 "$TMPDIR/mode.tape"
MODE_OUT=$(EIGS_TRACE="$TMPDIR/mode.tape" "$EIGS" "$TMPDIR/p_mode.eigs" 2>&1); MODE_RC=$?
MODE=$(file_mode "$TMPDIR/mode.tape")
if [ "$MODE_RC" = 0 ] && [ "$MODE" = -rw------- ] && head -1 "$TMPDIR/mode.tape" | grep -q '^V '; then
    ok "an existing 0644 tape file is narrowed to 0600 before recording"
else
    fail "existing tape file mode" "rc=$MODE_RC mode=$MODE"
fi

# The program fills the tape past its first flush, then reads the tape file
# through a file builtin and through a subprocess. Both must see the all-zero
# placeholder; the key reaches the file only at shutdown, and the finished
# tape still replays strictly.
ZERO_KEY=00000000000000000000000000000000
cat > "$TMPDIR/p_selfread.eigs" <<'EOF'
d is {}
i is 0
loop while i < 30000:
    d["k" + (str of i)] is i
    i is i + 1
tape is env_get of "EIGS_TRACE"
first is (split of [read_text of tape, "\n"])[0]
print of f"read_text {first}"
seen is exec_capture of ["head", "-n", "1", tape]
print of f"subprocess {trim of seen[1]}"
print of (len of (keys of d))
EOF
SELF_OUT=$(EIGS_TRACE="$TMPDIR/self.tape" "$EIGS" "$TMPDIR/p_selfread.eigs" 2>&1); SELF_RC=$?
SELF_HDR=$(head -1 "$TMPDIR/self.tape")
SELF_KEY=${SELF_HDR##* }
if [ "$SELF_RC" = 0 ] \
   && grep -qx "read_text V [0-9]* [^ ]* $ZERO_KEY" <<< "$SELF_OUT" \
   && grep -qx "subprocess V [0-9]* [^ ]* $ZERO_KEY" <<< "$SELF_OUT" \
   && grep -qx 30000 <<< "$SELF_OUT"; then
    ok "a recording program reads only the zero placeholder from its own tape"
else
    fail "recording program reads its own key" "rc=$SELF_RC out=$SELF_OUT"
fi
if grep -Eq '^[0-9a-f]{32}$' <<< "$SELF_KEY" && [ "$SELF_KEY" != "$ZERO_KEY" ]; then
    ok "the closed tape carries the live key in its V header"
else
    fail "closed tape key" "header=$SELF_HDR"
fi
# exec_capture is a replay boundary, so the replay row records the same
# program without the subprocess read.
grep -v -e '^seen is' -e '^print of f"subprocess' "$TMPDIR/p_selfread.eigs" > "$TMPDIR/p_selfread2.eigs"
SELF2_OUT=$(EIGS_TRACE="$TMPDIR/self2.tape" "$EIGS" "$TMPDIR/p_selfread2.eigs" 2>&1); SELF2_RC=$?
SELF_REP=$(EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$TMPDIR/self2.tape" "$EIGS" "$TMPDIR/p_selfread2.eigs" 2>&1); SELF_REP_RC=$?
if [ "$SELF2_RC" = 0 ] && [ "$SELF_REP_RC" = 0 ] && [ "$SELF_REP" = "$SELF2_OUT" ] \
   && grep -qx "read_text V [0-9]* [^ ]* $ZERO_KEY" <<< "$SELF_REP" \
   && [ "$(head -1 "$TMPDIR/self2.tape" | sed 's/.* //')" != "$ZERO_KEY" ]; then
    ok "the patched tape replays strictly"
else
    fail "patched tape replay" "rc=$SELF_REP_RC out=$SELF_REP"
fi
# A tape written to a pipe cannot be patched, so it never carries the key.
PIPE_OUT=$(EIGS_TRACE=/dev/stdout "$EIGS" "$TMPDIR/p_mode.eigs" 2>&1); PIPE_RC=$?
PIPE_HDR=$(grep '^V ' <<< "$PIPE_OUT")
if [ "$PIPE_RC" = 0 ] && [ "${PIPE_HDR##* }" = "$ZERO_KEY" ]; then
    ok "a tape on a pipe keeps the zero placeholder"
else
    fail "pipe tape key" "rc=$PIPE_RC header=$PIPE_HDR"
fi

echo
echo "REPLAY: $PASS passed, $FAIL failed"
[ "$FAIL" = "0" ] && exit 0 || exit 1
