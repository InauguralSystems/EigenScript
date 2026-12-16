echo "[18weakshapes] Generated weak-read cost"
weak_args=()
if [ ./eigenscript -ef ../build/release/eigenscript ]; then
    weak_args+=(--time)
fi
if python3 "$TESTS_DIR/weak_shapes.py" ./eigenscript "${weak_args[@]}"; then
    check "generated weak-read collection bound" ok ok
else
    check "generated weak-read collection bound" failed ok
fi
