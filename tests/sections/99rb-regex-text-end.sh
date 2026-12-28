echo "[99rb] Regex searches stop at the end of the text"
check_eigs_suite "empty matches at the end of a text" test_regex_bounds.eigs '^Tests: 42 | Pass: 42 | Fail: 0$'
echo ""
