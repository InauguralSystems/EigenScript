# [99ib] Inline-cache hit-path census (#1686).
echo "[99ib] inline-cache hit-path census"
TOTAL=$((TOTAL + 1))
ic_paths_out=$(bash "$TESTS_DIR/test_ic_paths.sh" 2>&1); ic_paths_rc=$?
if [ "$ic_paths_rc" -eq 0 ]; then
    PASS=$((PASS + 1)); printf '%s\n' "$ic_paths_out"
else
    FAIL=$((FAIL + 1)); printf '%s\n' "$ic_paths_out"
fi
TOTAL=$((TOTAL + 1))
if ic_check_out=$(bash "$TESTS_DIR/../tools/ic_paths_check.sh" 2>&1); then
    PASS=$((PASS + 1)); printf 'PASS: inline-cache population matches table\n'
else
    FAIL=$((FAIL + 1)); printf 'FAIL: inline-cache population matches table\n%s\n' "$ic_check_out"
fi
echo ""
