echo "[3349] File readers handle zero reported sizes (#3349)"
# Require the procfs checks wherever status is readable, even if file_exists fails.
if [ -r /proc/self/status ]; then
    zero_size_marker='^Tests: 22 | Pass: 22 | Fail: 0$'
else
    echo "  No readable /proc/self/status. Checking ordinary empty files."
    zero_size_marker="All tests passed"
fi
check_eigs_suite "zero-size file reads and caps" test_zero_size_reads.eigs "$zero_size_marker"
unset zero_size_marker
echo ""
