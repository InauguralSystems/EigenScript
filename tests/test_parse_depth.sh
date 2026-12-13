#!/bin/bash
# Regression: deeply nested prefix (`not`/`-`/`~`) and right-recursive `of`
# expressions must hit the parser depth guard and exit cleanly, never overflow
# the C stack (SIGSEGV rc 139). These recursion families bypassed the
# parse-depth guard before — a single malformed line crashed the runtime, which
# a public language must never do. A clean parse-error exit (rc 1) is correct.
set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
BIN="$(cd "$TESTS_DIR/.." && pwd)/src/eigenscript"
FAILURES=0

check_no_crash() {
    local name="$1" prog="$2"
    local f; f=$(mktemp /tmp/eigs_pd_XXXXXX.eigs)
    printf '%s' "$prog" > "$f"
    "$BIN" "$f" >/dev/null 2>&1; local rc=$?
    rm -f "$f"
    # 139 = SIGSEGV (stack overflow), 134 = SIGABRT. Anything else (0/1) is a
    # clean handle.
    if [ $rc -eq 139 ] || [ $rc -eq 134 ]; then
        echo "  FAIL: $name (crash rc=$rc)"
        FAILURES=$((FAILURES + 1))
    else
        echo "  PASS: $name (clean rc=$rc, no crash)"
    fi
}

check_no_crash "unary 'not' nesting bomb" "x is $(printf 'not %.0s' $(seq 1 50000))1"
check_no_crash "unary '-' nesting bomb"   "x is $(printf -- '-%.0s' $(seq 1 200000))1"
check_no_crash "'of' relation nesting bomb" "x is $(printf 'f of %.0s' $(seq 1 100000))1"
check_no_crash "mixed prefix nesting bomb" "x is $(printf 'not -~%.0s' $(seq 1 40000))1"

# Iterative chains (postfix accessors, left-assoc binops) build a deep AST
# without recursing, so they bypassed the parse-depth guard and overflowed the
# recursive compiler / free_ast walkers — a distinct vector from the prefix
# bombs above. They must be bounded, not crash.
check_no_crash "postfix index chain bomb"  "x is a$(printf '[0]%.0s' $(seq 1 1000))"
check_no_crash "postfix dot chain bomb"    "x is a$(printf '.b%.0s' $(seq 1 100000))"
check_no_crash "binop '+' chain bomb"      "x is 1$(printf '+1%.0s' $(seq 1 100000))"
check_no_crash "binop '&' chain bomb"      "x is 1$(printf '&1%.0s' $(seq 1 100000))"
check_no_crash "logical 'and' chain bomb"  "x is 1$(printf ' and 1%.0s' $(seq 1 100000))"

# A chain is flat. Its own bound protects downstream tree walkers.
gen_elif_chain() {
    local arms="$1" file="$2" i
    {
        printf '%s\n' 'x is 0' 'if x == 0:' '    print of 0'
        i=1
        while [ "$i" -lt "$arms" ]; do
            printf 'elif x == %d:\n    print of %d\n' "$i" "$i"
            i=$((i + 1))
        done
        printf '%s\n' 'else:' '    print of -1'
    } > "$file"
}

check_elif_contract() {
    local name="$1" mode="$2" file="$3" want_errors="$4" max_lines="$5"
    local rc stderr_lines got_errors
    if [ "$mode" = lint ]; then
        "$BIN" --lint "$file" >"$ELIF_TMP/stdout" 2>"$ELIF_TMP/stderr"
    else
        "$BIN" "$file" >"$ELIF_TMP/stdout" 2>"$ELIF_TMP/stderr"
    fi
    rc=$?
    stderr_lines=$(awk 'END { print NR + 0 }' "$ELIF_TMP/stderr")
    got_errors=$(awk '
        match($0, /[0-9]+ parse error\(s\)/) {
            value = substr($0, RSTART, RLENGTH)
            sub(/ parse error\(s\)/, "", value)
            count = value + 0
        }
        END { print count + 0 }
    ' "$ELIF_TMP/stderr")
    if [ "$rc" -eq 1 ] && [ "$got_errors" -eq "$want_errors" ] &&
       [ "$stderr_lines" -le "$max_lines" ]; then
        echo "  PASS: $name (rc=$rc, errors=$got_errors, stderr_lines=$stderr_lines)"
    else
        echo "  FAIL: $name (rc=$rc, errors=$got_errors, stderr_lines=$stderr_lines, wanted rc=1, errors=$want_errors, stderr_lines<=$max_lines)"
        sed -n '1,3p' "$ELIF_TMP/stderr" | sed 's/^/    /'
        FAILURES=$((FAILURES + 1))
    fi
}

ELIF_TMP=$(mktemp -d /tmp/eigs_elif_XXXXXX)
gen_elif_chain 1025 "$ELIF_TMP/over.eigs"
for mode in plain lint; do
    check_elif_contract "1025-arm chain: $mode" "$mode" "$ELIF_TMP/over.eigs" 1 3
done
gen_elif_chain 1000 "$ELIF_TMP/chain.eigs"
cat "$ELIF_TMP/chain.eigs" "$ELIF_TMP/chain.eigs" > "$ELIF_TMP/two.eigs"
if "$BIN" --lint "$ELIF_TMP/two.eigs" >"$ELIF_TMP/stdout" 2>"$ELIF_TMP/stderr"; then
    echo "  PASS: two 1000-arm chains lint independently"
else
    echo "  FAIL: two 1000-arm chains"
    FAILURES=$((FAILURES + 1))
fi

if [ "${EIGS_PARSE_DEPTH_RUN_LONG:-1}" -eq 1 ]; then
    gen_elif_chain 14000 "$ELIF_TMP/c14000.eigs"
    check_elif_contract "14,000-arm chain: plain mode stays bounded" plain \
        "$ELIF_TMP/c14000.eigs" 1 3
    check_elif_contract "14,000-arm chain: --lint stays bounded" lint \
        "$ELIF_TMP/c14000.eigs" 1 3
fi

rm -rf "$ELIF_TMP"

echo ""
exit "$FAILURES"
