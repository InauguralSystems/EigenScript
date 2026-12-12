echo "[88a] LSP harness completeness and missing prerequisites (#2314)"
if ! command -v python3 >/dev/null 2>&1; then
    # Section [88] requires Python in CI and reports its absence there.
    section_skip "python3 not available for LSP wrapper checks"
else
    TOTAL=$((TOTAL + 1))
    LSP_TEST_OUT=$(python3 "$TESTS_DIR/test_lsp_count_2314.py" 2>&1); LSP_TEST_RC=$?
    if child_plan_ok "$LSP_TEST_OUT" "$LSP_TEST_RC" '^PASS:' '^FAIL:' && rc_ok "$LSP_TEST_RC" "$LSP_TEST_OUT"; then
        PASS=$((PASS + 1)); echo "  PASS: LSP wrappers enforce the count and prerequisite policy"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: LSP wrappers (${CHILD_PLAN_ERROR:-rc=$LSP_TEST_RC})"
        printf '%s\n' "$LSP_TEST_OUT" | eigs_failure_output
    fi
fi
echo ""
