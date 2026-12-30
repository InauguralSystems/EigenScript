echo "[42q11] Elementwise builtins preserve empty lists and buffers (#3344)"
check_eigs_suite "empty tensors, default" test_empty_elementwise_3344.eigs '^Tests: 250 | Pass: 250 | Fail: 0$'
EIGS_STRICT=0 check_eigs_suite "empty tensors, EIGS_STRICT=0" test_empty_elementwise_3344.eigs '^Tests: 250 | Pass: 250 | Fail: 0$'
EIGS_STRICT=1 check_eigs_suite "empty tensors, EIGS_STRICT=1" test_empty_elementwise_3344.eigs '^Tests: 250 | Pass: 250 | Fail: 0$'
echo ""
