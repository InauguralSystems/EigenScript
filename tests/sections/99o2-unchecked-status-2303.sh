echo "[99o2] An unchecked exit 126/127 fails its section (#2303/#2304)"
check_binary_fingerprint
# The runner installs an ERR trap before [0] (__eigs_unchecked_status): a
# statement whose command could not run (a missing path, a launcher whose
# target is missing, a file that is not executable, a bare undefined name on
# bash 3.2) fails the section it is in. 1: the shell running this section, on
# the sourced path or a section plan, carries that trap.
TOTAL=$((TOTAL + 1))
UST_TRAP=$(trap -p ERR)
case "$UST_TRAP" in
    *'__eigs_unchecked_status "$?" "$BASH_COMMAND"'*)
        PASS=$((PASS + 1)); echo "  PASS: this runner carries the unchecked-status ERR trap (bash ${BASH_VERSINFO[0]})" ;;
    *)  FAIL=$((FAIL + 1)); echo "  FAIL: this runner has no unchecked-status ERR trap (trap -p ERR: '${UST_TRAP:-none}')" ;;
esac
# 2: the planted selftest, on bash 3.2 only. On Linux it is the
# tools/selftests.txt row (both runner paths); the macOS lane's bash 3.2 is
# the only CI bash without command_not_found_handle (#2304), so that lane runs
# it here, on the sourced path its own suite takes: the plants red, the clean
# control and the read captures green, and each mutation flipping its cases.
# It is started with "$BASH", the bash running this section, not `bash` from
# PATH (the bash() wrapper's `command bash`): this row is keyed on this
# shell's version, so it must measure this shell. The row reads the child's
# exit status and its pinned summary itself. A self-test is calibration, not a
# per-PR cost (hq RULES section 4), so the row runs on bash 3.2 except on the
# pull_request and merge_group events: nightly's macos-15-intel suite, a
# lanes=all dispatch and a local macOS run all take it.
if [ "${BASH_VERSINFO[0]}" -lt 4 ]; then
  case "${GITHUB_EVENT_NAME:-}" in
  pull_request|merge_group)
    echo "  note: the bash 3.2 unchecked-status selftest runs nightly and on a lanes=all dispatch, not on $GITHUB_EVENT_NAME (hq RULES section 4)" ;;
  *)
    TOTAL=$((TOTAL + 1))
    UST_OUT=$("$BASH" "$TESTS_DIR/test_unchecked_status_2303.sh" --selftest --sourced-only 2>&1); UST_RC=$?
    if [ "$UST_RC" -eq 0 ] && grep -qx 'unchecked-status selftest: 14 passed, 0 failed' <<< "$UST_OUT" \
       && grep -q '^unchecked-status selftest: runner bash major 3,' <<< "$UST_OUT"; then
        PASS=$((PASS + 1)); echo "  PASS: on bash 3.2 the planted 126/127 statements fail their section, and pass with the trap gutted"
    else
        FAIL=$((FAIL + 1)); echo "  FAIL: unchecked-status selftest on bash ${BASH_VERSINFO[0]} (rc=$UST_RC)"
    fi
    # The selftest's own words, whole, red or green: on the macOS lane this
    # is the #2304 verdict (the bare-name plant red, its control green).
    printf '%s\n' "$UST_OUT" | sed 's/^/      /' ;;
  esac
fi
unset UST_TRAP UST_OUT UST_RC
echo ""
