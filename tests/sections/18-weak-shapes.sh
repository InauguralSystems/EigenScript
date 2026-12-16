echo "[18weakshapes] Generated weak-read cost"
if python3 "$TESTS_DIR/weak_shapes.py" ./eigenscript --time; then
    check "generated weak-read collection bound" ok ok
else
    check "generated weak-read collection bound" failed ok
fi
