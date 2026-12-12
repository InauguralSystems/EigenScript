echo "[45o] HTTP response write deadline"
TOTAL=$((TOTAL + 1))
# Link only the write loop and its dependencies from the included server.
HTTP_WRITE_OUT=$(
    work=$(mktemp -d "${TMPDIR:-/tmp}/eigs_write.XXXXXX") || exit 1
    trap 'rm "$work/test" 2>/dev/null; rmdir "$work"' EXIT
    strip_unused=-Wl,--gc-sections
    if [ "$(uname -s)" = Darwin ]; then strip_unused=-Wl,-dead_strip; fi
    ${CC:-cc} $WERROR_FLAGS -I. -DEIGENSCRIPT_EXT_HTTP=1 -ffunction-sections \
        -fdata-sections "$strip_unused" "$TESTS_DIR/test_http_write_deadline.c" \
        float_int.c -lm -o "$work/test" 2>&1 || exit 1
    $EIGS_TMO "$work/test" 2>&1
); HTTP_WRITE_RC=$?
if rc_ok "$HTTP_WRITE_RC" "$HTTP_WRITE_OUT" &&
   grep -qxF 'PASS: partial writes share the response deadline' <<< "$HTTP_WRITE_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: partial writes share the response deadline"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: HTTP write deadline (rc=$HTTP_WRITE_RC)"
    printf '%s\n' "$HTTP_WRITE_OUT"
fi
unset HTTP_WRITE_OUT HTTP_WRITE_RC
echo ""
