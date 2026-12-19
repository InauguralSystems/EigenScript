#!/bin/bash
# Import completion includes every module, even those with no public functions.
set -eu
cd "$(dirname "$0")/.."
out=${1:-src/lsp_stdlib_index.h}
# The header is committed and CI checks it is current
# (tools/lsp_builtin_index_check.sh). A fresh clone gives files arbitrary
# times, so make may ask to regenerate it; a build without python3 keeps the
# committed copy rather than failing (#3204). Generating a missing header still
# needs python3.
if ! command -v python3 >/dev/null 2>&1 && [ -f "$out" ]; then
    echo "$0: python3 not found; keeping the committed $out" >&2
    touch "$out"
    exit 0
fi
exec python3 tools/api_reference.py --lib-header "$out"
