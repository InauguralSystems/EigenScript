echo "[20trim] trim agrees with numeric parsing on ASCII whitespace (#3293)"
check_eigs_suite "trim handles all six ASCII whitespace characters and preserves other bytes" \
    test_trim_ascii_whitespace.eigs "All tests passed."
