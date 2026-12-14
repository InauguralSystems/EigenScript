#!/bin/sh
# The editor consumes the same entries as the generated reference.
set -eu
cd "$(dirname "$0")/.."
exec python3 tools/api_reference.py --header "${1:-src/lsp_builtin_index.h}"
