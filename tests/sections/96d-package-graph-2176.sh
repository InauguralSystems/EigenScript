echo "[96d] Transitive and development dependencies (#2176, #2213)"
TOTAL=$((TOTAL + 1))
PKG_GRAPH_OUT=$(python3 "$TESTS_DIR/test_pkg_graph.py" ./eigenscript 2>&1); PKG_GRAPH_RC=$?
if rc_ok "$PKG_GRAPH_RC" "$PKG_GRAPH_OUT" && grep -q '^Ran 11 tests ' <<< "$PKG_GRAPH_OUT" && grep -qxF 'OK' <<< "$PKG_GRAPH_OUT"; then
    PASS=$((PASS + 1))
    echo "  PASS: package graph resolution, dev dependencies and install refusals"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: package graph (rc=$PKG_GRAPH_RC)"
    printf '%s\n' "$PKG_GRAPH_OUT"
fi
unset PKG_GRAPH_OUT PKG_GRAPH_RC
echo ""
