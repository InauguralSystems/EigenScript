#!/usr/bin/env bash
# str_len_scaling.sh -- `len of` a STRING must not cost more per call as the
# string grows: O(1), read from the cached length #1183 added (#1192).
#
#   EIGENSCRIPT=src/eigenscript bash bench/str_len_scaling.sh   # the gate
#   bash bench/str_len_scaling.sh --selftest                     # prove it can fail
#
#   exit 0  measured: the per-call cost grows by at most MAX_GROWTH (1.10)
#   exit 1  measured: it grows past MAX_GROWTH, so `len of` is not O(1)
#   exit 2  could not measure (no profiler, a probe that failed or printed the
#           wrong thing, an unreadable count). Nothing is claimed about `len of`.
#
# WHAT IT MEASURES. A probe builds a string of N characters with builtins
# (`fill` and `join`, so the only loop in the program is the measured one) and
# calls `len of` on it K times in a loop. Cachegrind counts the instructions
# the whole process retires (Ir) at K1 and at K2 calls, and
# (Ir(K2) - Ir(K1)) / (K2 - K1) is the cost of ONE loop iteration at that
# length: start-up, the string's construction and the JIT's compile are the
# same in both runs and cancel. That is taken at N1 and at N2 = 8 x N1, and the
# verdict is their ratio, per execution tier. A healthy build reads exactly
# 1.0000 in both tiers: the per-call Ir is the same to the instruction at both
# lengths. The per-call Ir itself depends on the compiler and build recipe, so
# no figure is pinned here; the bench job logs its own (run 47782575402 read
# 2131.00 with the JIT off and 2112.00 with it on). The #1192 mutation --
# `builtin_len` returning `make_int(strlen(arg->data.strv.ptr))` instead of
# `make_int(val_str_len(arg))` -- has read between 3.8 and 4.9 on the builds
# measured so far (two machines, `make` and `./build.sh`); its exact figure
# also depends on the machine, and the gate needs only that it is above 1.10.
#
# WHY INSTRUCTIONS AND NOT A WALL CLOCK. The first attempt timed `len of` in
# the indexing gate's loop (tests/test_string_scaling.sh) and could not stay:
# its healthy and unhealthy readings overlapped under load. An Ir count of one
# binary on one input does not depend on the machine's load, so there is no
# noise band to place a threshold inside: the healthy reading is 1.0000 run
# after run, and MAX_GROWTH only has to sit above it.
#
# WHY ONLY THE RELEASE BUILD. EIGS_STR_LEN_CHECK (the asan, valgrind and
# poison profiles; see the Makefile) re-derives every cached length with
# strlen(3) at every read, so `len of` IS O(n) in those builds by design, and
# this gate reads them RED -- correctly. It does not try to tell the profiles
# apart: #1191 showed that a binary's content is not evidence of how it was
# compiled. The lane is declared instead. Its one caller is the `bench` job in
# .github/workflows/ci.yml, a merge-queue required check, which measures the
# release binary `./build.sh` just built; no sanitizer lane and no suite
# section runs it. Its --selftest (a tools/selftests.txt row) plants only
# subjects whose shape is the same in every profile.
#
# WHAT IT DOES NOT COVER. Exactly one operation on one type: `len of` on a
# string. Indexing (`s[i]`) is tests/test_string_scaling.sh's, timed apart so
# neither operation's cost dilutes the other's. Absolute cost is not judged
# (a uniformly slower `len of` passes); bench/check_regression.sh judges that.
set -u

DIR="$(cd "$(dirname "$0")" && pwd)"
EIGS="${EIGENSCRIPT:-$DIR/../src/eigenscript}"
VALGRIND="${VALGRIND:-valgrind}"

# The verdict's bound on (per-call Ir at N2) / (per-call Ir at N1). An O(1)
# operation reads 1.00 here -- measured 1.0000 exactly, both tiers -- and one
# that touches every character reads up to N2/N1 = 8. The #1192 mutant has read
# 3.8-4.9 (machine-dependent). 1.10 leaves 10% for a future change to the loop's own constant
# cost; any per-call cost that grows by more than that between the two lengths
# goes red, however cheap the scan per character. The selftest pins the bound
# below 1.25 and plants a 1.15 reading that must go red.
MAX_GROWTH=1.10
N1=20000
N2=160000
# Both counts are past the JIT's default OSR threshold (5000 back edges), so
# the "on" tier's K2 - K1 extra iterations all run in compiled code; each run
# also has to report a compile, or the tier is refused (see ir_once).
K1=10000
K2=30000
TIERS="off on"

fail() { echo "str-len-scaling: INSTRUMENT ERROR: $*" >&2; return 2; }

write_probe() {  # write_probe FILE SUBJECT OP WANT
    # SUBJECT builds `s` from `target`; OP is called once per iteration and
    # must equal WANT every time, so the reported hit count proves the loop
    # ran `calls` times on the subject it was asked for.
    cat > "$1" <<EOF
argv is args of null
target is floor of (num of argv[0])
calls is floor of (num of argv[1])
s is $2
define probe(s, target, calls) as:
    local i is 0
    local hits is 0
    loop while i < calls:
        if ($3) == $4:
            hits is hits + 1
        i is i + 1
    return hits
r is probe of [s, target, calls]
print of f"{len of s} {calls} {r}"
EOF
}

# The gate's subject: a string of `target` characters, built without a loop.
STR_SUBJECT='join of [(fill of [floor of (target / 10), "abcdefghij"]), ""]'

ir_once() {  # ir_once TIER PROBE N K -> prints the run's Ir
    local tier=$1 probe=$2 n=$3 k=$4 rc got compiled count
    # Sanitized environment: an inherited EIGS_* variable can change what the
    # runtime does (EIGS_REPLAY serves recorded argv), so every one is dropped
    # and the tier is set explicitly. EIGS_JIT_STATS makes the runtime report
    # how many chunks it compiled, which is how the tier is confirmed.
    ( for v in $(compgen -e); do case $v in EIGS_*) unset "$v" ;; esac; done
      export EIGS_JIT_STATS=1
      [ "$tier" = off ] && export EIGS_JIT_OFF=1
      exec "$VALGRIND" --tool=cachegrind --cache-sim=no --cachegrind-out-file=/dev/null \
          "$EIGS" "$probe" "$n" "$k" ) >"$WORK/out" 2>"$WORK/err"
    rc=$?
    if [ "$rc" -ne 0 ]; then
        # A positive count on a failed run is not a measurement: the profiler
        # prints its summary whatever the program did.
        fail "profiler/probe exited $rc at n=$n k=$k (JIT $tier); stderr tail:"
        tail -5 "$WORK/err" | sed 's/^/    /' >&2
        return 2
    fi
    got=$(grep -cE '^[0-9]+ [0-9]+ [0-9]+$' "$WORK/out")
    if [ "$got" -ne 1 ] || [ "$(grep -E '^[0-9]+ [0-9]+ [0-9]+$' "$WORK/out")" != "$n $k $k" ]; then
        # A reading for another size, or from a loop that did not run `k`
        # times on the right answer, is not a reading of this one.
        fail "probe printed '$(tr '\n' ' ' < "$WORK/out")' at n=$n k=$k (JIT $tier), want exactly '$n $k $k'"
        return 2
    fi
    compiled=$(sed -n 's/^\[jit\] .*compiled=\([0-9][0-9]*\).*/\1/p' "$WORK/err")
    case "$tier:$compiled" in
        off:0) ;;
        on:[1-9]*) case "$compiled" in *[!0-9]*) fail "unparsable JIT report '$compiled'"; return 2 ;; esac ;;
        on:0) fail "JIT on, but the runtime compiled nothing at n=$n k=$k: that row would measure the interpreter"; return 2 ;;
        off:*[0-9]*) fail "JIT off, but the runtime reports $compiled compiled chunk(s) at n=$n k=$k"; return 2 ;;
        *) fail "no single '[jit] ... compiled=N' report at n=$n k=$k (JIT $tier)"; return 2 ;;
    esac
    count=$(sed -n 's/.*I *refs: *\([0-9][0-9,]*\).*/\1/p' "$WORK/err" | tr -d ,)
    case "$count" in
        ''|*[!0-9]*) fail "no single cachegrind 'I refs' count at n=$n k=$k (JIT $tier): '$count'"; return 2 ;;
    esac
    [ "$count" -gt 0 ] || { fail "a zero instruction count at n=$n k=$k (JIT $tier)"; return 2; }
    printf '%s\n' "$count"
}

per_call() {  # per_call TIER PROBE N -> prints Ir per loop iteration at length N
    local a b
    a=$(ir_once "$1" "$2" "$3" "$K1") || return 2
    b=$(ir_once "$1" "$2" "$3" "$K2") || return 2
    [ "$b" -gt "$a" ] || { fail "Ir did not grow from $K1 to $K2 calls at n=$3 (JIT $1): $a -> $b"; return 2; }
    awk -v a="$a" -v b="$b" -v d=$((K2 - K1)) 'BEGIN { printf "%.2f\n", (b - a) / d }'
}

judge() {  # judge PROBE -> prints the rows and the worst growth; rc 0 / 1 / 2
    local probe=$1 tier c1 c2 g worst=0 worst_tier=""
    for tier in $TIERS; do
        c1=$(per_call "$tier" "$probe" "$N1") || return 2
        c2=$(per_call "$tier" "$probe" "$N2") || return 2
        g=$(awk -v a="$c1" -v b="$c2" 'BEGIN { printf "%.4f\n", b / a }')
        printf '  tier JIT %-3s Ir per call %10s at %6d chars, %10s at %6d chars; growth %s\n' \
            "$tier" "$c1" "$N1" "$c2" "$N2" "$g"
        if awk -v g="$g" -v w="$worst" 'BEGIN { exit !(g + 0 > w + 0) }'; then worst=$g; worst_tier=$tier; fi
    done
    [ -n "$worst_tier" ] || { fail "no tier was measured"; return 2; }
    echo "worst growth: $worst  (max $MAX_GROWTH; O(1) reads 1.00, a full scan up to $((N2 / N1)).00; worst tier: JIT $worst_tier)"
    awk -v g="$worst" -v m="$MAX_GROWTH" 'BEGIN { exit !(g + 0 <= m + 0) }' || return 1
    return 0
}

setup() {
    case " $TIERS " in *" off "*) ;; *) fail "TIERS must include off"; return 2 ;; esac
    [ -x "$EIGS" ] || { fail "no runtime at $EIGS (set EIGENSCRIPT=)"; return 2; }
    command -v "$VALGRIND" >/dev/null 2>&1 || { fail "no profiler '$VALGRIND' (install valgrind)"; return 2; }
    WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs-strlen.XXXXXX") || { fail "cannot make a scratch dir"; return 2; }
    trap 'rm -rf "$WORK"' EXIT
}

if [ "${1:-}" = --selftest ]; then
    # Planted subjects, each judged by the same functions the gate uses. The
    # stand-in profiler runs nothing: it prints the program's line, the
    # runtime's JIT report and an Ir count, each planted per case, so the
    # verdict and refusal paths are pinned without a build. The last two
    # cases run the real profiler and runtime on subjects whose cost shape
    # (O(1) list `len of`, O(n) `path_ext`) does not depend on
    # EIGS_STR_LEN_CHECK. They are run on the release binary only: an ASan
    # build does not run under Valgrind at all.
    echo "PLAN: 15"
    setup || exit 2
    pass=0 bad=0
    ok() { echo "  PASS: $1"; pass=$((pass + 1)); }
    no() { echo "  FAIL: $1"; bad=$((bad + 1)); }
    expect() {  # expect NAME WANT-RC WANT-SUBSTRING OUTPUT RC
        if [ "$5" -eq "$2" ] && grep -qF -- "$3" <<< "$4"; then ok "$1 (rc $5)"
        else no "$1 (rc $5, want $2 and '$3')"; printf '%s\n' "$4" | sed 's/^/      /'; fi
    }
    awk -v m="$MAX_GROWTH" 'BEGIN { exit !(m + 0 > 1.0 && m + 0 < 1.25) }' \
        && ok "MAX_GROWTH $MAX_GROWTH lies strictly between 1.00 and 1.25" \
        || no "MAX_GROWTH $MAX_GROWTH is outside (1.00, 1.25): a widened bound admits real scans"
    [ "$N2" -ge $((8 * N1)) ] && [ "$K1" -ge 10000 ] && [ "$K2" -ge $((K1 + 10000)) ] \
        && ok "N2 >= 8 x N1, K1 >= 10000 (twice the OSR threshold), K2 - K1 >= 10000" \
        || no "the lengths or call counts shrank (N1=$N1 N2=$N2 K1=$K1 K2=$K2)"

    stub="$WORK/valgrind-stub"
    cat > "$stub" <<'STUB'
#!/bin/sh
# Stand-in profiler: argv is --tool --cache-sim --out-file RUNTIME PROBE N K.
n=$6; k=$7
base=$((5000000 + n * 10))
# per-call cost: 1000 Ir at the short length, 1000 x STUB_GROWTH at the long one.
pc=$(awk -v n="$n" -v g="${STUB_GROWTH:-1}" 'BEGIN { printf "%d", (n > 20000) ? 1000 * g : 1000 }')
count=$((base + k * pc))
compiled=1; [ -n "${EIGS_JIT_OFF:-}" ] && compiled=0
hits=$k; size=$n; rc=0
case "${STUB_PLANT:-}" in
    nonzero-exit)  rc=1 ;;
    no-count)      count="" ;;
    wrong-size)    size=20000 ;;
    short-loop)    hits=$((k - 1)) ;;
    jit-silent)    [ -z "${EIGS_JIT_OFF:-}" ] && compiled=0 ;;
    jit-leaked)    compiled=1 ;;
    flat-count)    count=$base ;;
esac
echo "$size $k $hits"
echo "[jit] scanned=1 compiled=$compiled cache_used=0 cache_full_rejects=0" >&2
[ -n "$count" ] && echo "==1== I refs:        $count" >&2
exit $rc
STUB
    chmod +x "$stub" || exit 2
    probe="$WORK/stub-probe.eigs"; : > "$probe"
    run_stub() {  # run_stub PLANT GROWTH -> output; sets RC
        OUT=$(STUB_PLANT="$1" STUB_GROWTH="$2" VALGRIND="$stub" judge "$probe" 2>&1); RC=$?
    }
    run_stub "" 1.00;   expect "control: a flat per-call cost reads 1.0000 and passes" 0 "worst growth: 1.0000" "$OUT" "$RC"
    run_stub "" 1.05;   expect "a 1.05 growth is inside the bound and passes" 0 "worst growth: 1.0500" "$OUT" "$RC"
    run_stub "" 1.15;   expect "a mild scan (1.15 growth) is caught" 1 "worst growth: 1.1500" "$OUT" "$RC"
    run_stub "" 3.82;   expect "a full-scan growth like the #1192 mutant's (planted 3.82) is caught" 1 "worst growth: 3.8200" "$OUT" "$RC"
    run_stub nonzero-exit 1; expect "a failed run with a positive count is refused, not measured" 2 "exited 1" "$OUT" "$RC"
    run_stub no-count 1;     expect "a run with no Ir count is refused" 2 "no single cachegrind 'I refs' count" "$OUT" "$RC"
    run_stub wrong-size 1;   expect "a probe that measured another length is refused" 2 "want exactly '160000 10000 10000'" "$OUT" "$RC"
    run_stub short-loop 1;   expect "a loop that did not make every call is refused" 2 "want exactly" "$OUT" "$RC"
    run_stub jit-silent 1;   expect "a JIT-on run that compiled nothing is refused" 2 "would measure the interpreter" "$OUT" "$RC"
    run_stub jit-leaked 1;   expect "a JIT-off run that compiled code is refused" 2 "JIT off, but the runtime reports" "$OUT" "$RC"
    run_stub flat-count 1;   expect "a count that does not grow with the calls is refused" 2 "Ir did not grow" "$OUT" "$RC"

    # The real profiler and runtime. `len of` on a LIST is O(1) in every
    # profile (EIGS_STR_LEN_CHECK touches strings only): it must pass.
    # `path_ext of` a string with no dot scans every character in every
    # profile: the gate's own measurement must call it superlinear.
    write_probe "$WORK/list.eigs" 'fill of [target, 0]' 'len of s' target
    OUT=$(judge "$WORK/list.eigs" 2>&1); RC=$?
    expect "real runtime: len of a list (O(1) in every profile) passes" 0 "worst growth: 1.0" "$OUT" "$RC"
    write_probe "$WORK/scan.eigs" "$STR_SUBJECT" 'path_ext of s' '""'
    OUT=$(judge "$WORK/scan.eigs" 2>&1); RC=$?
    expect "real runtime: an O(n) scan per call (path_ext) is caught" 1 "worst growth:" "$OUT" "$RC"
    printf '%s\n' "$OUT" | sed -n 's/^worst growth: \([0-9.]*\).*/  (the real scan read \1)/p'

    echo "str-len-scaling selftest: $pass passed, $bad failed"
    [ "$bad" -eq 0 ] && [ "$pass" -eq 15 ] && exit 0
    exit 1
fi

setup || exit 2
write_probe "$WORK/len.eigs" "$STR_SUBJECT" 'len of s' target
echo "runtime: $EIGS"
echo "== str-len-scaling: Ir per \`len of s\` call at $N1 and $N2 characters (calls $K1 -> $K2) =="
judge "$WORK/len.eigs"; rc=$?
case $rc in
    0) echo "PASS: len of a string is O(1) in the string's length" ;;
    1) echo "FAIL: len of a string costs more per call as the string grows -- the cached length (#1183) is not what it reads (#1192)" ;;
    *) echo "str-len-scaling: no verdict (instrument error above)" ;;
esac
exit $rc
