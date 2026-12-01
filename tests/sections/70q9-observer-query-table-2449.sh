echo "[70q9] frozen observer-query table (#2449 repair bar)"
observer_table_out=$(mktemp "${TMPDIR:-/tmp}/eigs-observer-table.XXXXXX") || exit 1
observer_table_err=$(mktemp "${TMPDIR:-/tmp}/eigs-observer-table-err.XXXXXX") || {
    rm -f "$observer_table_out"
    exit 1
}
"$EIGS" ../tests/observer_query_table.eigs >"$observer_table_out" 2>"$observer_table_err"
observer_table_rc=$?
observer_table_match=0
observer_table_diagnostics=$(cat "$observer_table_err")
if rc_ok "$observer_table_rc" "$observer_table_diagnostics" &&
   cmp -s ../tests/observer_query_table.expected "$observer_table_out"; then
    observer_table_match=1
else
    diff -u ../tests/observer_query_table.expected "$observer_table_out" || true
    [ -z "$observer_table_diagnostics" ] || printf '%s\n' "$observer_table_diagnostics"
fi
check "observer-query answers match the #2449 origin/main repair bar byte for byte" "$observer_table_match" 1
rm -f "$observer_table_out" "$observer_table_err"
echo ""
