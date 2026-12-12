#!/bin/bash
# Wrapper for the LSP behavioral tests (test_lsp.py). Builds the eigenlsp
# binary if needed. Only local runs may skip a missing prerequisite (#2314).
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$TESTS_DIR/.." && pwd)"

policy=optional
if [ "${GITHUB_ACTIONS:-}" = true ] || [ "${CI:-}" = true ] || [ "${CI:-}" = 1 ]; then
    policy=required
fi
if ! command -v python3 >/dev/null 2>&1; then
    if [ "$policy" = required ]; then
        echo "  FAIL: python3 not available — CI requires the LSP tests"
        exit 1
    fi
    echo "  SKIP: python3 not available — LSP tests skipped"
    exit 0
fi

LSP="$ROOT/src/eigenlsp"
# Presence is not freshness: `make` does not build eigenlsp, so this section
# could drive a binary from an earlier tree. See tests/aux_binary.sh.
. "$TESTS_DIR/aux_binary.sh"
aux_binary_fresh "$LSP" lsp eigenlsp LSP "$policy"
case $? in
    2) exit 0 ;;
    1) exit 1 ;;
esac

make --no-print-directory -C "$ROOT" lsp-arming-test || exit 1
EIGENLSP="$LSP" EIGENLSP_ARMING="$ROOT/build/release/test_lsp_arming" python3 "$TESTS_DIR/test_lsp.py"
