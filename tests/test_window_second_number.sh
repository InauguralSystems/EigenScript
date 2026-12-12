#!/usr/bin/env bash
# #2433: a binding's value windows are made at its second number. This runs
# every program in window_second_number/progs/ (four tiers) on the binary
# under test and compares each output and exit code with
# window_second_number/expect/, written by this file with WSN_RECORD=<dir> from
# a release build of the base (beeb3991 when they were recorded).
# stall1_fin.eigs of the given program set is left out: it loops without end.
set -u
EIGS=${1:-${EIGS:-$(cd "$(dirname "$0")/.." && pwd)/src/eigenscript}}
D="$(cd "$(dirname "$0")" && pwd)/window_second_number"
TMO=${EIGS_TMO:-}
if [ -z "$TMO" ]; then
    if command -v timeout >/dev/null 2>&1; then TMO="timeout 180"
    elif command -v gtimeout >/dev/null 2>&1; then TMO="gtimeout 180"; fi
fi
TMP=$(mktemp -d "${TMPDIR:-/tmp}/eigs_wsn.XXXXXX") || { echo "FAIL: mktemp"; exit 1; }
trap 'rm -rf "$TMP"' EXIT
REC=${WSN_RECORD:-}
fails=0; runs=0

# check NAME LABEL ACTUAL: compare ACTUAL with expect/NAME, or record it.
check() {
    if [ -n "$REC" ]; then
        if [ -f "$REC/$1" ] && ! cmp -s "$REC/$1" "$3"; then
            fails=$((fails + 1)); echo "FAIL: record: $2 differs from an earlier tier"
        fi
        cp "$3" "$REC/$1"; return 0
    fi
    if [ ! -f "$D/expect/$1" ]; then
        fails=$((fails + 1)); echo "FAIL: $2: no expectation"
    elif cmp -s "$D/expect/$1" "$3"; then
        echo "PASS: $2"
    else
        fails=$((fails + 1)); echo "FAIL: $2: output differs from the base's"
        diff "$D/expect/$1" "$3" | head -8 | sed 's/^/    /'
    fi
}

progs=0
for p in "$D"/progs/*.eigs; do
    [ -f "$p" ] || continue
    progs=$((progs + 1)); b=$(basename "$p" .eigs)
    for tier in off default osr trace; do
        runs=$((runs + 1)); o="$TMP/$b.$tier.out"; w="$TMP/$b.$tier.d"; mkdir -p "$w"
        case $tier in
            off) te="EIGS_JIT_OFF=1" ;; default) te="" ;;
            osr) te="EIGS_JIT_OSR_THRESHOLD=1" ;; trace) te="EIGS_TRACE=$w/t.tape" ;;
        esac
        (cd "$w" && env -u EIGS_JIT_OFF -u EIGS_JIT_OSR_THRESHOLD -u EIGS_TRACE $te \
            $TMO "$EIGS" "$p" < /dev/null > "$o" 2>&1; echo "rc=$?" >> "$o")
        check "$b.prog.out" "$b.eigs tier=$tier" "$o"
        rm -rf "$w"
    done
done

nprog=$(ls "$D/progs" | grep -c '\.eigs$')
nexp=$(ls "$D/expect" | grep -c '\.out$')
echo "window-second-number: programs=$progs/$nprog runs=$runs expectations=$nexp failures=$fails"
[ "$progs" -gt 0 ] && [ "$progs" -eq "$nprog" ] && [ "$runs" -eq $((4 * nprog)) ] ||
    { echo "FAIL: examined $progs of $nprog programs in $runs runs"; exit 1; }
[ -n "$REC" ] || [ "$nexp" -eq $nprog ] || { echo "FAIL: $nexp expectations for $nprog cases"; exit 1; }
[ "$fails" -eq 0 ]
