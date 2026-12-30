echo "[3328] Duplicate parameter names"
check_binary_fingerprint

param_error_3328() {
    local expected=$1 out err rc result=ok
    printf '%s\n' "$2" > "$PARAM_DIR_3328/input.eigs"
    out=$("$EIGS" "$PARAM_DIR_3328/input.eigs" 2>"$PARAM_DIR_3328/err"); rc=$?
    err=$(cat "$PARAM_DIR_3328/err")
    if ! rc_expect 1 "$rc" "$out$err" || [ -n "$out" ] ||
       ! grep -qxF "Parse error line $expected" <<< "$err" ||
       ! grep -q '^1 parse error(s)' <<< "$err"; then
        result="rc=$rc stdout=$out stderr=$err"
    fi
    check "$expected" "$result" ok
}

duplicate_param_3328() {
    local line=$1 col=$2 msg="duplicate parameter '$3'" out err rc result=ok
    param_error_3328 "$line:$col: $msg" "$4"
    out=$("$EIGS" --lint --json "$PARAM_DIR_3328/input.eigs" 2>"$PARAM_DIR_3328/err"); rc=$?
    err=$(cat "$PARAM_DIR_3328/err")
    if ! rc_expect 1 "$rc" "$out$err" || ! python3 -c '
import json, sys
d, = json.load(sys.stdin)
actual = (d["code"], d["severity"], d["line"], d["column"], d["message"])
expected = ("E002", "error", int(sys.argv[1]), int(sys.argv[2]), sys.argv[3])
sys.exit(actual != expected)
' "$line" "$col" "$msg" <<< "$out"; then
        result="rc=$rc stdout=$out stderr=$err"
    fi
    check "--lint --json $line:$col: $msg" "$result" ok
}

if PARAM_DIR_3328=$(mktemp -d "${TMPDIR:-/tmp}/eigs-params-3328.XXXXXX"); then
    duplicate_param_3328 1 16 a 'define last(a, a) as:
    return a
print of (last of [1, 2])
print of (thread_join of (spawn of [last, 1, 2]))'
    duplicate_param_3328 2 5 x 'define f(x, y,
    x is 2) as:
    return x'
    duplicate_param_3328 2 5 a 'define f(a is 1,
    a
) as:
    return a'
    duplicate_param_3328 1 10 a 'f is (a, a) => a'
    duplicate_param_3328 2 5 when 'f is (when, x,
    when, when) => x'

    # Keep a single, more specific error for an already invalid signature.
    param_error_3328 "1:12: expected ',' between parameters 'a' and 'b'" 'f is (a, a b) => a'
    param_error_3328 '1: function exceeds 16 parameters' 'define f(a,a,b,c,d,e,f,g,h,i,j,k,l,m,n,o,p) as:
    return a'
    rm -rf "$PARAM_DIR_3328"
else
    check "temporary directory for parameter tests" failed ok
fi

PARAM_OK_3328=$("$EIGS" -e 'define f(x, X is x + 1) as:
    local inc is (x) => x + 1
    return [x, X, inc of X]
print of (f of 2)' 2>&1); PARAM_RC_3328=$?
check_program_status "nested parameter reuse" "$PARAM_RC_3328" "$PARAM_OK_3328" '[2, 3, 4]'
unset PARAM_DIR_3328 PARAM_OK_3328 PARAM_RC_3328
unset -f param_error_3328 duplicate_param_3328
echo ""
