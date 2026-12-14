#!/bin/bash
# The same registration entries own both published surfaces.
set -eu
cd "$(dirname "$0")/.."
if [ "${1:-}" != --selftest ]; then
    python3 tools/api_reference.py --check
    exit
fi

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work"/{src,tools,docs/reference}
cp src/*.c src/*.h "$work/src/"
mkdir -p "$work/tests"
cp -R tests/builtin_errors "$work/tests/"
cp tools/builtin_error_table.py tools/api_reference.py tools/lsp_builtin_index_sources.txt "$work/tools/"
cp docs/reference/BUILTINS.md "$work/docs/reference/"
cd "$work"
check() { python3 tools/api_reference.py --check; }
reject() {
    local out
    if out=$(check 2>&1) || ! grep -Fq "$1" <<< "$out"; then
        echo "unexpected result for $1: $out" >&2
        exit 1
    fi
    echo "  PASS: $1"
}
check
echo '/* stale */' >>src/lsp_builtin_index.h
reject lsp_builtin_index.h
python3 tools/api_reference.py
sed -i.bak '/^<!-- api:begin /a\
stale
' docs/reference/BUILTINS.md
reject BUILTINS.md
python3 tools/api_reference.py
echo 'env_set_local_owned(env, "undocumented", make_builtin(test));' >>src/builtins.c
reject 'undocumented: missing @api'
mkdir lib
echo 'define new_function(x) as:' >lib/sample.eigs
if out=$(python3 tools/api_reference.py --validate-lib lib 2>&1) ||
    ! grep -Fq 'sample.eigs:1:new_function: missing @api' <<< "$out"; then
    echo "unexpected library result: $out" >&2
    exit 1
fi
echo '  PASS: undocumented library function'
echo 'lsp-builtin-index selftest: 4 passed, 0 failed'
