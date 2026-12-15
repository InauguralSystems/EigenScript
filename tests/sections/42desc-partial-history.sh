echo "[42desc] Dynamic observer reads require binding history"
EIGS_JIT_OFF=1 check_eigs_suite "descriptor read of an unselected name (interpreter)" \
    test_desc_partial_history.eigs "DESC_PARTIAL_HISTORY_PASS"
EIGS_JIT_ENTRY_THRESHOLD=1 check_eigs_suite "descriptor read of an unselected name (JIT)" \
    test_desc_partial_history.eigs "DESC_PARTIAL_HISTORY_PASS"
