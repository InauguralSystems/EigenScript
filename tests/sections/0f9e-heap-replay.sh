echo "[0f9e] Generated heap replay boundaries"
check_binary_fingerprint
source "$TESTS_DIR/suite_variant.sh"
# The hosted release built by build.sh has no variant directory. Run the
# subprocess sweep there and on make release, once per release suite.
case "$(suite_binary_variant)" in
    ''|release)
        TOTAL=$((TOTAL + 1))
        if python3 "$TESTS_DIR/heap_replay.py" ./eigenscript; then
            PASS=$((PASS + 1))
        else
            FAIL=$((FAIL + 1))
            echo "  FAIL: generated heap replay"
        fi
        ;;
    *) section_skip "[0f9e] generated heap replay runs on release" ;;
esac
