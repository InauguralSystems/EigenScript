echo "[42m4] Emitted JIT ranges cover the #2528 buffer stores (#2560)"
if [ "$JIT_BACKEND" = jit-backend=none ]; then
    section_skip "JIT n/a (no backend): buffer-store emission requires the x86-64 JIT"
else
    TOTAL=$((TOTAL + 1))
    store_emission_out=$(python3 "$TESTS_DIR/test_jit_buffer_store_emission_2560.py" "$EIGS" 2>&1)
    store_emission_rc=$?
    if rc_ok "$store_emission_rc" "$store_emission_out" && [ "$store_emission_rc" -eq 0 ] &&
       [ "$(grep -c '^PASS:' <<< "$store_emission_out")" -eq 4 ]; then
        PASS=$((PASS + 1)); echo "  PASS: entry and OSR ranges cover the store at both float indexes"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: buffer-store emission"
        printf '%s\n' "$store_emission_out" | sed 's/^/    /'
    fi
fi
