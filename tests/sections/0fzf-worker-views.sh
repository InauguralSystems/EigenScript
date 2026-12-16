echo "[0fzf] Worker views of handles and namespaces"
check_binary_fingerprint
for wv_mode in default interpreter observed; do
    wv_env=(-u EIGS_JIT_OFF -u EIGS_OBS_FORCE)
    if [ "$wv_mode" != default ]; then wv_env+=(EIGS_JIT_OFF=1); fi
    if [ "$wv_mode" = observed ]; then wv_env+=(EIGS_OBS_FORCE=1); fi
    for wv_file in test_worker_handle_view.eigs confine_keys_modules/confine_keys.eigs; do
        TOTAL=$((TOTAL + 1))
        wv_expected="worker handle: PASS"
        if [ "$wv_file" != test_worker_handle_view.eigs ]; then wv_expected="confine keys: PASS"; fi
        wv_out=$(suite_program_run "${wv_file##*/}" $EIGS_TMO env "${wv_env[@]}" ./eigenscript "$TESTS_DIR/$wv_file" </dev/null 2>&1)
        wv_rc=$?
        if rc_ok "$wv_rc" "$wv_out" && grep -Fxq "$wv_expected" <<< "$wv_out"; then
            PASS=$((PASS + 1))
            echo "  PASS: $wv_file ($wv_mode)"
        else
            FAIL=$((FAIL + 1))
            echo "  FAIL: $wv_file ($wv_mode, rc=$wv_rc)"
            printf '%s\n' "$wv_out" | eigs_failure_output
        fi
    done
done
