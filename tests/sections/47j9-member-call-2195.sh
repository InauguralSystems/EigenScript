echo "[47j9] Member call diagnostics"
check_member_call() {
    local want=$1 label=$2 script=$3 expected=$4 dir program out rc
    TOTAL=$((TOTAL + 1))
    dir=$(mktemp -d "${TMPDIR:-/tmp}/member-call.XXXXXX") || return 1
    program="$dir/test.eigs"
    printf '%s\n' "$script" > "$program"
    out=$($EIGS_TMO ./eigenscript "$program" </dev/null 2>&1); rc=$?
    rm -f "$program"
    rmdir "$dir"
    if rc_expect "$want" "$rc" "$out" && grep -qF "$expected" <<< "$out"; then
        PASS=$((PASS + 1))
        echo "  PASS: $label"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: $label (rc=$rc, expected $expected)"
        printf '%s\n' "$out" | eigs_failure_output
    fi
}
check_member_call 1 "module typo suggests a public member" 'import list
list.fliter of [[1], (v) => true]' "Did you mean 'filter'?"
check_member_call 0 "missing member fails before its argument runs" 'import list
try:
    list.fliter of (1 // 0)
catch err:
    print of (err.kind + " " + err.message)' "undefined_name module 'list' has no member 'fliter'"
check_member_call 0 "reading a null field still succeeds" 'd is {"f": null}
print of d.f' "null"
check_member_call 1 "calling a null field identifies it" 'd is {"f": null}
d.f of 1' "cannot call null (d.f)"
check_member_call 0 "nested argument calls preserve the outer callee" 'define invoke(d) as:
    d.f of [len of [[1]]]
try:
    invoke of {"f": null}
catch err:
    print of (err.kind + " " + err.message)' "type_mismatch cannot call null (d.f)"
echo ""
