echo "[18g] Float operand and index range diagnostics (#1849, #2489)"
EIGS_JIT_OFF=1 check_eigs_suite "float diagnostics: interpreter" test_float_index_range_1849.eigs "Fail: 0"
check_eigs_suite "float diagnostics: default JIT" test_float_index_range_1849.eigs "Fail: 0"
EIGS_JIT_OSR_THRESHOLD=1 check_eigs_suite "float diagnostics: OSR" test_float_index_range_1849.eigs "Fail: 0"
float_diag_tape=$(mktemp "${TMPDIR:-/tmp}/float-diag-2489.XXXXXX") || exit 1
EIGS_TRACE="$float_diag_tape" check_eigs_suite "float diagnostics: record" test_float_index_range_1849.eigs "Fail: 0"
if grep -qF ' load_file_source=' "$float_diag_tape"; then
    EIGS_REPLAY="$float_diag_tape" check_eigs_suite "float diagnostics: replay" test_float_index_range_1849.eigs "Fail: 0"
else
    TOTAL=$((TOTAL + 1))
    FAIL=$((FAIL + 1))
    echo "  FAIL: float diagnostics tape lacks the recorded test library"
fi
rm -f "$float_diag_tape"
unset float_diag_tape
