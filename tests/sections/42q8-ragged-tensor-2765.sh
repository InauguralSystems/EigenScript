echo "[42q8] Tensor arithmetic requires rectangular list matrices (#2765)"
check_eigs_suite "ragged tensor rows, default" test_ragged_tensor_2765.eigs '^Tests: 37 | Pass: 37 | Fail: 0$'
EIGS_STRICT=0 check_eigs_suite "ragged tensor rows, EIGS_STRICT=0" test_ragged_tensor_2765.eigs '^Tests: 37 | Pass: 37 | Fail: 0$'
EIGS_STRICT=1 check_eigs_suite "ragged tensor rows, EIGS_STRICT=1" test_ragged_tensor_2765.eigs '^Tests: 37 | Pass: 37 | Fail: 0$'
echo ""
