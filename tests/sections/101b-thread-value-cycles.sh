echo "[101b] Lists and dictionaries dropped with live workers (#1862)"
check_binary_fingerprint
for gc_mt_case in gc_mt_workers.eigs:3 gc_mt_main.eigs:400 gc_mt_readers.eigs:1990000; do
    gc_mt_file=${gc_mt_case%:*}
    TOTAL=$((TOTAL + 1))
    gc_mt_out=$(suite_program_run "$gc_mt_file" $EIGS_TMO ./eigenscript "$TESTS_DIR/$gc_mt_file" </dev/null 2>&1); gc_mt_rc=$?
    if [ "$gc_mt_rc" -eq 0 ] && [ "$(lsan_classify_name "$gc_mt_out")" = none ] &&
       [ "$gc_mt_out" = "${gc_mt_case#*:}" ]; then
        PASS=$((PASS + 1))
        echo "  PASS: $gc_mt_file exact answer and leak-clean"
    else
        FAIL=$((FAIL + 1))
        echo "  FAIL: $gc_mt_file (rc=$gc_mt_rc, expected ${gc_mt_case#*:} and no sanitizer report)"
        printf '%s\n' "$gc_mt_out" | eigs_failure_output
    fi
done
unset gc_mt_case gc_mt_file gc_mt_out gc_mt_rc
echo ""
