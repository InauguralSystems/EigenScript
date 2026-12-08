echo "[18g2] Non-finite subscripts name themselves in the integer refusal (#2600; interpreter/JIT/OSR)"
EIGS_JIT_OFF=1 check_eigs_suite "nan/inf/-inf subscripts: interpreter" test_nonfinite_index_message_2600.eigs "Fail: 0"
check_eigs_suite "nan/inf/-inf subscripts: default" test_nonfinite_index_message_2600.eigs "Fail: 0"
EIGS_JIT_OSR_THRESHOLD=1 check_eigs_suite "nan/inf/-inf subscripts: OSR" test_nonfinite_index_message_2600.eigs "Fail: 0"
