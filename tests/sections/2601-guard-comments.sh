# #2601: no comment in src/*.c or src/*.h describes an argument guard as
# raising only under EIGS_STRICT. Since #2502 the guards raise type_mismatch
# in every EIGS_STRICT state. tools/guard_comment_check.sh prints the scanned
# population and every stale sentence it finds. This row needs its OK verdict,
# a nonzero population, and exactly the one reviewed waiver (json_decode's own
# strict-decode flag), so a second waiver needs this row edited too.
echo "[2601] Guard comments describe the raise in every EIGS_STRICT state (#2601)"
TOTAL=$((TOTAL + 1))
GUARD_COMMENT_OUT=$(bash "$TESTS_DIR/../tools/guard_comment_check.sh" 2>&1); GUARD_COMMENT_RC=$?
GUARD_COMMENT_RE='^guard-comment: files=[1-9][0-9]* comments=[1-9][0-9]* guard_sites=[1-9][0-9]* patterns=[1-9][0-9]* waivers=1 waivers_used=1 stale_sentences=0$'
if [ "$GUARD_COMMENT_RC" -eq 0 ] && grep -qE "$GUARD_COMMENT_RE" <<< "$GUARD_COMMENT_OUT" \
   && grep -qxF 'guard-comment: OK' <<< "$GUARD_COMMENT_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: no comment uses a stale guard phrasing ($(grep '^guard-comment: files=' <<< "$GUARD_COMMENT_OUT"))"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: a stale guard phrasing or a failed scan (rc=$GUARD_COMMENT_RC); output follows"
    printf '%s\n' "$GUARD_COMMENT_OUT" | sed 's/^/    | /'
fi
echo ""
