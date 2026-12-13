echo "[47j6] SGD list and buffer arithmetic, argument errors and writes (#2495, #2444, #2547)"
# Clear any inherited setting in the child, keeping the runner's timeout.
EIGS_TMO="env -u EIGS_STRICT $EIGS_TMO" check_eigs_suite "SGD, default" test_sgd_update_refused_2495.eigs '^Tests: 112 | Pass: 112 | Fail: 0$'
EIGS_STRICT=0 check_eigs_suite "SGD, EIGS_STRICT=0" test_sgd_update_refused_2495.eigs '^Tests: 112 | Pass: 112 | Fail: 0$'
EIGS_STRICT=1 check_eigs_suite "SGD, EIGS_STRICT=1" test_sgd_update_refused_2495.eigs '^Tests: 112 | Pass: 112 | Fail: 0$'
check_eigs_suite "SGD overflow under EIGS_STRICT=1 leaves every cell intact" \
    "test_sgd_update_refused_strict_2495.eigs" "All tests passed"
echo ""
