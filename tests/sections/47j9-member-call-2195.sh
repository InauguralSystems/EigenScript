echo "[47j9] Member call diagnostics"
check_stderr "module typo suggests a public member" 'import list
list.fliter of [[1], (v) => true]' "Did you mean 'filter'?"
check_stdout "missing member fails before its argument runs" 'import list
try:
    list.fliter of (1 // 0)
catch err:
    print of (err.kind + " " + err.message)' "undefined_name module 'list' has no member 'fliter'"
check_stdout "reading a null field still succeeds" 'd is {"f": null}
print of d.f' "null"
check_stderr "calling a null field identifies it" 'd is {"f": null}
d.f of 1' "cannot call null (d[.]f)"
check_stdout "nested argument calls preserve the outer callee" 'define invoke(d) as:
    d.f of [len of [[1]]]
try:
    invoke of {"f": null}
catch err:
    print of (err.kind + " " + err.message)' "type_mismatch cannot call null (d.f)"
echo ""
