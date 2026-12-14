#!/bin/bash
# Import completion includes every module, even those with no public functions.
set -eu
cd "$(dirname "$0")/.."
exec python3 tools/api_reference.py --lib-header "${1:-src/lsp_stdlib_index.h}"
