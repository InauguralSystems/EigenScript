echo "[42q9] Tensor results over the element cap raise limit"
check_eigs_suite "no builtin writes, or drops, a result over the cap" test_tensor_limit.eigs '^Tests: 31 | Pass: 31 | Fail: 0$'
echo ""
