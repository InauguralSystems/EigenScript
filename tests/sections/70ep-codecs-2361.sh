echo "[70ep] Base64 and URL codecs against Python (#2361)"
CODECS_OUT=$(python3 "$TESTS_DIR/test_codecs_2361.py" "$EIGS" 2>&1); CODECS_RC=$?
TOTAL=$((TOTAL + 1))
if rc_ok "$CODECS_RC" "$CODECS_OUT" && [ "$CODECS_RC" -eq 0 ] &&
   grep -qxF 'PASS: codec differential compared=19670' <<< "$CODECS_OUT"; then
    PASS=$((PASS + 1)); echo "  PASS: Base64 and URL codecs"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: Base64 and URL codecs (rc=$CODECS_RC)"
fi
printf '%s\n' "$CODECS_OUT" | sed 's/^/    /'
unset CODECS_OUT CODECS_RC
echo ""
