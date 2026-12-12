#!/bin/bash
echo "PLAN: 23"
# #1142/#1143: the trace tape under threads and states.
#
# Probe-gated. Cwd is src/ when the suite invokes this (tests/run_all_tests.sh
# does `cd .../src`). Prints PASS:/FAIL: lines. Exit 0 iff FAIL=0.
#
# --selftest feeds the parser a torn tape and an empty tape and requires
# both red, plus a well-formed fixture green. The suite pins the PASS count.
set -u

TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/../src" && pwd)"
EIGS="$SRC_DIR/eigenscript"

PASS=0
FAIL=0
TMPDIR=$(mktemp -d -t eigs_trace_mt.XXXXXX)
trap 'rm -rf "$TMPDIR"' EXIT

ok()   { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1${2:+ ($2)}"; FAIL=$((FAIL+1)); }

# Grammar from docs/TRACE.md. Prints: lines well malformed nrec ocfg examined
# examined == lines, and is asserted > 0 by callers. A check that examined 0
# items is a FAIL (mechanical-gates §121).
parse_tape() {
    local file=$1
    if [ ! -s "$file" ]; then
        echo "0 0 0 0 0 0"
        return
    fi
    awk '
    # A value is one token, a fully quoted string, or a bracketed/braced
    # collection — and never carries a GLUED second record. The glue test
    # is deliberately over-broad (a string value whose CONTENT looks like
    # "…A x=1" is called malformed): erring toward malformed makes a check
    # go red, never silently green.
    function value_ok(v) {
        if (v == "") return 0
        if (v ~ /[^ ][AN] [^= ]+=/) return 0            # glued second record
        if (v ~ /^"([^"\\]|\\.)*"$/) return 1           # quoted string
        if (v ~ /^b?\[.*\]$/) return 1                  # list / buffer
        if (v ~ /^\{.*\}$/) return 1                    # dict
        return (v !~ / /)                               # one token
    }
    # Every pattern is anchored to the WHOLE line and describes EXACTLY one
    # record. `N random=0.5N monotonic_ns=17` and `A x=1A y=2` are two
    # records glued by a tear and must be malformed, not well-formed.
    function ok_line(s, v) {
        if (s == "E") return 1
        if (s ~ /^L [0-9][0-9]* [0-9][0-9]*$/) return 1
        if (s ~ /^S [0-9][0-9]* [^ ]+ [0-9][0-9]* [0-9][0-9]*$/) return 1
        if (s ~ /^O [0-9][0-9]* cfg [^ ]+ [^ ]+ [0-9][0-9]* [^ ]+$/) return 1
        if (s ~ /^O [0-9][0-9]* win [^ ]+ [0-9][0-9]*$/) return 1
        if (s ~ /^V [0-9][0-9]* [^ ]+$/) return 1
        if (s ~ /^B [0-9][0-9]* [0-9][0-9]* [0-9][0-9]* [0-9][0-9]* (root (-|[0-9a-f]+)|host [0-9a-f]+|child [0-9][0-9]* [0-9][0-9]*|local)$/) return 1
        if (s ~ /^C [0-9][0-9]* /) return 1
        if (s ~ /^[AN] [0-9][0-9]* [^= ]+=/) {
            v = s
            sub(/^[AN] [0-9][0-9]* [^= ]+=/, "", v)
            return value_ok(v)
        }
        return 0
    }
    {
        lines++
        if (ok_line($0)) {
            well++
            if ($0 ~ /^N [0-9][0-9]* /) nrec++
            if ($0 ~ /^O [0-9][0-9]* cfg /) ocfg++
        } else malformed++
    }
    END {
        if (lines == "") lines=0
        if (well == "") well=0
        if (malformed == "") malformed=0
        if (nrec == "") nrec=0
        if (ocfg == "") ocfg=0
        print lines+0, well+0, malformed+0, nrec+0, ocfg+0, lines+0
    }' "$file"
}

if [ ! -x "$EIGS" ]; then
    echo "  FAIL: eigenscript binary not found at $EIGS"
    echo "TRACE_MT: 0 passed, 1 failed"
    exit 1
fi

selftest() {
    local torn="$TMPDIR/torn.tape"
    local empty="$TMPDIR/empty.tape"
    local good="$TMPDIR/good.tape"
    printf '%s\n' 'V 5 0.43.0' '30257A r=570844060311' '30101653L 7' \
        'N 0 random=0.5N 0 monotonic_ns=17' 'A 0 x=1A 0 y=2' > "$torn"
    : > "$empty"
    printf '%s\n' 'V 5 0.43.0' 'B 0 1 1 0 root -' 'O 0 cfg 0.001 0.01 10 0.001' 'L 0 1' 'N 0 random=0.5' 'A 0 x=1' E > "$good"

    local t_lines t_well t_mal t_n t_o t_ex
    read -r t_lines t_well t_mal t_n t_o t_ex <<< "$(parse_tape "$torn")"
    if [ "$t_mal" -gt 0 ] && [ "$t_ex" -gt 0 ]; then
        ok "selftest: torn tape is red (malformed=$t_mal examined=$t_ex)"
    else
        fail "selftest: torn tape is red" "malformed=$t_mal examined=$t_ex"
    fi

    read -r t_lines t_well t_mal t_n t_o t_ex <<< "$(parse_tape "$empty")"
    if [ "$t_ex" -eq 0 ] && [ "$t_lines" -eq 0 ]; then
        ok "selftest: empty tape is red (examined=0)"
    else
        fail "selftest: empty tape is red" "examined=$t_ex lines=$t_lines"
    fi
    # The live checks refuse examined==0; this row proves the empty fixture
    # is the input that trips that refusal, not a parser that always says 0.
    if [ "$t_ex" -eq 0 ]; then
        ok "selftest: empty tape examined==0 is the live-check refusal"
    else
        fail "selftest: empty tape examined==0 is the live-check refusal" "examined=$t_ex"
    fi

    read -r t_lines t_well t_mal t_n t_o t_ex <<< "$(parse_tape "$good")"
    if [ "$t_mal" -eq 0 ] && [ "$t_ex" -eq 7 ] && [ "$t_n" -eq 1 ]; then
        ok "selftest: well-formed fixture is green (examined=$t_ex N=$t_n)"
    else
        fail "selftest: well-formed fixture is green" \
             "malformed=$t_mal examined=$t_ex N=$t_n"
    fi

    local concat_n concat_a
    concat_n="$TMPDIR/concat_n.tape"
    concat_a="$TMPDIR/concat_a.tape"
    printf '%s\n' 'N 0 random=0.5N 0 monotonic_ns=17' > "$concat_n"
    printf '%s\n' 'A 0 x=1A 0 y=2' > "$concat_a"
    read -r t_lines t_well t_mal t_n t_o t_ex <<< "$(parse_tape "$concat_n")"
    if [ "$t_mal" -gt 0 ]; then
        ok "selftest: concatenated N records are red (malformed=$t_mal)"
    else
        fail "selftest: concatenated N records are red" "malformed=$t_mal well=$t_well"
    fi
    read -r t_lines t_well t_mal t_n t_o t_ex <<< "$(parse_tape "$concat_a")"
    if [ "$t_mal" -gt 0 ]; then
        ok "selftest: concatenated A records are red (malformed=$t_mal)"
    else
        fail "selftest: concatenated A records are red" "malformed=$t_mal well=$t_well"
    fi

    echo ""
    echo "TRACE_MT_SELFTEST: $PASS passed, $FAIL failed"
    [ "$FAIL" -eq 0 ]
}

if [ "${1:-}" = "--selftest" ]; then
    selftest
    exit $?
fi

# ---- structural checks -------------------------------------------------

# #1143: the decide-then-decrement TOCTOU in eigs_close (read the live-state
# count, then release; two concurrent closers both see 2 and neither shuts
# the tape) is UNOBSERVABLE from a harness on this box — the critic's
# close-toctou mutant was killed 0/10 by the behavioural train and 0/2000 by
# a barrier'd double-close stress, on the fixed tree AND on the planted bug
# alike. A class no oracle can see is closed BY CONSTRUCTION instead:
# eigs_process_state_release() decides and decrements in one step under
# g_attached_lock and returns whether the caller was last, and these rows pin
# the construction — the close path takes its answer from that return value
# and reads no count, and the bare count reader keeps its single non-close
# caller. Reintroducing the bug therefore has to ADD a count read, which
# these rows fail deterministically (mutant close-toctou, 10/10) instead of
# hoping a ~100 ns window tears.
#
# Residual (mechanical-gates §6): these are TEXT checks over C source. They
# pin the SHAPE of the close decision, not the atomicity of the decrement
# itself — that rests on g_attached_lock in src/state.c, which no check here
# reads. A close path added in a NEW function is also out of scope: the
# population is `eigs_close` plus every caller of the count reader, and a
# third spelling (a helper that both reads a count and releases) would need
# this list extended.
echo "=== close-count-toctou (structural: the close path reads no count) ==="
EMBED_C="$SRC_DIR/eigs_embed.c"
if [ ! -f "$EMBED_C" ]; then
    fail "close-count-toctou: src/eigs_embed.c not found" "$EMBED_C"
else
    close_body=$(awk '/^void eigs_close\(EigsState \*st\) \{/ {f=1}
                      f {print}
                      f && /^\}$/ {exit}' "$EMBED_C")
    body_lines=$(printf '%s\n' "$close_body" | grep -c .)
    # Vacuity (§121): a renamed or reshaped eigs_close yields an empty body
    # and every row below would pass having examined nothing.
    if [ "$body_lines" -gt 5 ]; then
        ok "close-count-toctou: eigs_close body located (examined=$body_lines lines)"
    else
        fail "close-count-toctou: eigs_close body located" "examined=$body_lines lines"
    fi
    n_release=$(printf '%s\n' "$close_body" | grep -c 'eigs_process_state_release(st)')
    if [ "$n_release" -eq 1 ]; then
        ok "close-count-toctou: eigs_close releases exactly once (n=$n_release)"
    else
        fail "close-count-toctou: eigs_close releases exactly once" "n=$n_release"
    fi
    n_count=$(printf '%s\n' "$close_body" \
              | grep -cE 'eigs_process_state_count|g_live_states|state_live_count')
    if [ "$n_count" -eq 0 ]; then
        ok "close-count-toctou: eigs_close reads no live-state count (n=$n_count)"
    else
        fail "close-count-toctou: eigs_close reads no live-state count separately" \
             "n=$n_count first=$(printf '%s\n' "$close_body" | grep -nE 'eigs_process_state_count|g_live_states|state_live_count' | head -1)"
    fi
fi
# The bare count reader is pinned to ONE caller, and that caller is not a
# close decision: trace_shutdown frees the process-wide arm-name table only
# when no sibling state can still read it. A second caller anywhere is either
# a new close decision (the bug) or a deliberate change that updates this pin.
count_callers=$(grep -n 'eigs_process_state_count()' "$SRC_DIR"/*.c "$SRC_DIR"/*.h 2>/dev/null || true)
n_callers=$(printf '%s\n' "$count_callers" | grep -c .)
caller_files=$(printf '%s\n' "$count_callers" | sed 's/:.*//' | sed 's#.*/##' | sort -u | tr '\n' ' ')
if [ "$n_callers" -eq 1 ] && [ "$caller_files" = "trace.c " ]; then
    ok "close-count-toctou: the live-state count has exactly 1 caller (trace.c)"
else
    fail "close-count-toctou: the live-state count has exactly 1 caller (trace.c)" \
         "n=$n_callers files='$caller_files'"
fi

# ---- live probes -------------------------------------------------------

echo "=== worker-tape (2 workers x 2000 x 3 nondet) ==="
tape="$TMPDIR/workers.tape"
EIGS_TRACE="$tape" "$EIGS" "$TESTS_DIR/trace_mt_workers.eigs" >"$TMPDIR/workers.out" 2>"$TMPDIR/workers.err"
wrc=$?
read -r lines well mal nrec ocfg examined <<< "$(parse_tape "$tape")"
if [ "$wrc" -eq 0 ]; then
    ok "worker-tape: program exited 0"
else
    fail "worker-tape: program exited 0" "rc=$wrc"
fi
if [ "$examined" -gt 0 ]; then
    ok "worker-tape: parser examined lines > 0 (examined=$examined)"
else
    fail "worker-tape: parser examined lines > 0" "examined=$examined"
fi
if [ "$examined" -eq "$lines" ] && [ "$lines" -gt 0 ]; then
    ok "worker-tape: examined == lines ($lines)"
else
    fail "worker-tape: examined == lines" "examined=$examined lines=$lines"
fi
if [ "$mal" -eq 0 ]; then
    ok "worker-tape: malformed == 0"
else
    fail "worker-tape: malformed == 0" "malformed=$mal e.g. $(grep -vE '^(V |B |L |S |A |N |O |C |E$)' "$tape" | head -1)"
fi
if [ "$nrec" -eq 12000 ]; then
    ok "worker-tape: N == 12000"
else
    fail "worker-tape: N == 12000" "N=$nrec well=$well"
fi
if [ "$well" -eq "$lines" ]; then
    ok "worker-tape: every line well-formed"
else
    fail "worker-tape: every line well-formed" "well=$well lines=$lines"
fi

echo "=== single-worker control ==="
stape="$TMPDIR/single.tape"
EIGS_TRACE="$stape" "$EIGS" "$TESTS_DIR/trace_mt_single.eigs" >"$TMPDIR/single.out" 2>"$TMPDIR/single.err"
src=$?
read -r slines swell smal snrec socfg sexamined <<< "$(parse_tape "$stape")"
if [ "$src" -eq 0 ] && [ "$smal" -eq 0 ] && [ "$snrec" -eq 6000 ] && [ "$sexamined" -gt 0 ]; then
    ok "single-worker: N == 6000 malformed == 0 (unchanged)"
else
    fail "single-worker: N == 6000 malformed == 0" \
         "rc=$src N=$snrec malformed=$smal examined=$sexamined"
fi

echo "=== large-answer worker tape (N+C groups stay atomic) ==="
# Four workers simultaneously record values which require continuation records.
# Replaying with a changed live value must reproduce stdout exactly.  The
# reader's framing loop also makes an ordinary record inserted between N and C
# a loud malformed-tape error rather than silently assigning C to another N.
large_value=$(awk 'BEGIN { for (i = 0; i < 70000; i++) printf "%c", 120 }')
EIGS_TRACE_LARGE_VALUE=$large_value
export EIGS_TRACE_LARGE_VALUE
large_tape="$TMPDIR/large-workers.tape"
EIGS_TRACE="$large_tape" "$EIGS" "$TESTS_DIR/trace_mt_large_workers.eigs" \
    >"$TMPDIR/large-workers.rec" 2>"$TMPDIR/large-workers.rec.err"
large_record_rc=$?
EIGS_TRACE_LARGE_VALUE=changed
export EIGS_TRACE_LARGE_VALUE
EIGS_REPLAY="$large_tape" "$EIGS" "$TESTS_DIR/trace_mt_large_workers.eigs" \
    >"$TMPDIR/large-workers.rep" 2>"$TMPDIR/large-workers.rep.err"
large_replay_rc=$?
large_n=$(grep -c '^N [0-9][0-9]* env_get=@' "$large_tape" || true)
large_c=$(grep -c '^C [0-9][0-9]* ' "$large_tape" || true)
if [ "$large_record_rc" -eq 0 ] && [ "$large_replay_rc" -eq 0 ] \
   && cmp -s "$TMPDIR/large-workers.rec" "$TMPDIR/large-workers.rep" \
   && [ "$large_n" -eq 16 ] && [ "$large_c" -eq 16 ]; then
    ok "large-answer workers: 16 N+C answers replay byte-identically"
else
    fail "large-answer workers: 16 N+C answers replay byte-identically" \
         "record=$large_record_rc replay=$large_replay_rc N=$large_n C=$large_c"
fi

# Put a valid ordinary record between the first framed N and its C.  This is
# precisely the corruption that an unlocked multi-record writer could create.
awk 'BEGIN { inserted=0 }
     /^N [0-9][0-9]* env_get=@/ && !inserted {
         print; split($0, f, " "); print "L " f[2] " 999"; inserted=1; next
     }
     { print }' "$large_tape" >"$TMPDIR/large-workers-interleaved.tape"
EIGS_REPLAY="$TMPDIR/large-workers-interleaved.tape" "$EIGS" \
    "$TESTS_DIR/trace_mt_large_workers.eigs" >/dev/null 2>"$TMPDIR/large-workers-interleaved.err"
interleaved_rc=$?
if [ "$interleaved_rc" -eq 3 ] \
   && grep -q 'malformed v11 .*N value' "$TMPDIR/large-workers-interleaved.err" \
   && grep -q 'refusing to replay' "$TMPDIR/large-workers-interleaved.err"; then
    ok "large-answer reader rejects a record interleaved between N and C"
else
    fail "large-answer reader rejects a record interleaved between N and C" \
         "rc=$interleaved_rc err=$(cat "$TMPDIR/large-workers-interleaved.err")"
fi
unset EIGS_TRACE_LARGE_VALUE

echo "=== long-scope-name (S record keeps its full name and newline, #1157) ==="
# emit_scope_transition staged `S <fn> <depth> <serial>` through tp_printf's
# 128-byte buffer: a name of 121+ chars lost its tail AND the newline, and
# the next record was glued on (`S faaa…a 1 2A q=2`). Live writer runs: short
# controls, the boundary on each side, and much longer names.
for nlen in 5 120 121 160 1000; do
    lname=$(awk -v n="$nlen" 'BEGIN { s = "f"; while (length(s) < n) s = s "a"; print s }')
    printf '%s\n' "define $lname() as:" "    q is 2" "    return q" \
        "print of ($lname of null)" > "$TMPDIR/longname.eigs"
    ltape="$TMPDIR/longname_$nlen.tape"
    EIGS_TRACE="$ltape" "$EIGS" "$TMPDIR/longname.eigs" \
        >"$TMPDIR/longname.out" 2>"$TMPDIR/longname.err"
    lrc=$?
    read -r llines lwell lmal lnrec locfg lexamined <<< "$(parse_tape "$ltape")"
    # The S record is exact (full spelling, depth, serial) and the record
    # after it is the body's assignment, on its own line.
    lnext=$(awk -v want="S 0 $lname 1 2" '$0 == want { getline; print; exit }' "$ltape")
    if [ "$lrc" -eq 0 ] && [ "$(cat "$TMPDIR/longname.out")" = "2" ] \
       && [ "$lexamined" -gt 0 ] && [ "$lmal" -eq 0 ] && [ "$lnext" = "A 0 q=2" ]; then
        ok "long-scope-name: $nlen-char name, exact S record then A q=2 (examined=$lexamined)"
    else
        fail "long-scope-name: $nlen-char name, exact S record then A q=2" \
             "rc=$lrc malformed=$lmal examined=$lexamined next='$lnext' S=$(grep '^S 0 f' "$ltape" | cut -c1-40)"
    fi
done

echo "=== replay-workers (causal streams, no live fallback) ==="
# Build a synthetic tape with this binary's V header + 6000 tagged N random=0.5.
hdr="$TMPDIR/hdr.tape"
printf 'print of 1\n' > "$TMPDIR/one.eigs"
EIGS_TRACE="$hdr" "$EIGS" "$TMPDIR/one.eigs" >/dev/null 2>&1
vline=$(head -1 "$hdr" 2>/dev/null || true)
rtape="$TMPDIR/replay.tape"
{
    printf '%s\n' "$vline" 'B 0 1 1 0 root -' \
        'B 1 2 1 0 child 0 1' 'B 2 3 1 0 child 0 2'
    i=0
    while [ "$i" -lt 6000 ]; do
        printf 'N %d random=0.5\n' $((i % 2 + 1))
        i=$((i + 1))
    done
    echo E
} > "$rtape"
EIGS_REPLAY="$rtape" "$EIGS" "$TESTS_DIR/trace_mt_replay_workers.eigs" \
    >"$TMPDIR/replay.out" 2>"$TMPDIR/replay.err"
rrc=$?
if [ "$rrc" -eq 0 ] && grep -q '^a=' "$TMPDIR/replay.out"; then
    ok "replay-workers: two independent worker streams replay"
else
    fail "replay-workers: two independent worker streams replay" "rc=$rrc err=$(cat "$TMPDIR/replay.err")"
fi

# Missing, signed, overflowed, and concatenated stream tags are all red.  The
# header is copied from this v11 binary and each short N value is valid v11
# syntax, so these fixtures reach stream-tag validation rather than framing or
# format-version rejection.
printf 'print of (random of null)\n' > "$TMPDIR/take.eigs"
for bad in 'N random=0.5' 'N -1 random=0.5' 'N 18446744073709551616 random=0.5' 'N 0 random=0.5N 1 random=0.4'; do
    { printf '%s\n' "$vline" 'B 0 1 1 0 root -'; printf '%s\n' "$bad" E; } > "$TMPDIR/bad-id.tape"
    EIGS_REPLAY="$TMPDIR/bad-id.tape" "$EIGS" "$TMPDIR/take.eigs" >/dev/null 2>"$TMPDIR/bad-id.err"
    brc=$?
    tape_format=$(printf '%s\n' "$vline" | awk '{print $2}')
    if [ "$brc" -eq 3 ] && grep -q "malformed v${tape_format} stream id" "$TMPDIR/bad-id.err"; then
        ok "parser rejects malformed stream tag: $bad"
    else
        fail "parser rejects malformed stream tag: $bad" "rc=$brc"
    fi
done

echo ""
echo "TRACE_MT: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
