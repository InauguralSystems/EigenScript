echo "[18weakshapes] Generated weak-read cost"
. "$TESTS_DIR/suite_variant.sh"
# The 10x time gate compares wall times, which a sanitizer build distorts
# (and multiplies about tenfold). Instrumented builds still check the
# collection bound and that every handle dies with its owner.
ws_time=--time
ws_flags=$(make -s --no-print-directory -C .. "print-FLAGS_$(suite_binary_variant)" 2>/dev/null)
case "$ws_flags" in *sanitize=*) ws_time= ;; esac
if python3 "$TESTS_DIR/weak_shapes.py" ./eigenscript $ws_time; then
    check "generated weak-read collection bound" ok ok
else
    check "generated weak-read collection bound" failed ok
fi
