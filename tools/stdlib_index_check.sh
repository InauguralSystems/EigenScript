#!/bin/bash
# Library headings are maintained separately from generated builtin entries.
set -u
cd "$(dirname "$0")/.."
check_lib_modules() {
    local rc=0 stem
    for m in lib/*.eigs; do
        stem=$(basename "$m" .eigs)
        if ! grep -q "lib/$stem" docs/reference/STDLIB.md; then
            echo "UNDOCUMENTED MODULE: lib/$stem has no docs/reference/STDLIB.md heading"
            rc=1
        fi
    done
    # No module may have more than one '### lib/<name>' heading — the index was
    # once assembled from two overlapping regions and four modules shipped twice.
    local dups
    dups=$(grep -oE '^### lib/[a-zA-Z0-9_]+\.eigs' docs/reference/STDLIB.md | sort | uniq -d)
    if [ -n "$dups" ]; then
        echo "DUPLICATE STDLIB.md entries (each module heading must appear once):"
        echo "$dups" | sed 's/^### /  - /'
        rc=1
    fi
    return $rc
}

if [ "${1:-}" = --selftest ]; then
    work=$(mktemp -d) || exit 2
    trap 'rm -rf "$work"' EXIT
    mkdir -p "$work/lib" "$work/docs/reference" || exit 2
    touch "$work/lib/sample.eigs" || exit 2
    echo "### lib/sample.eigs" > "$work/docs/reference/STDLIB.md"
    (cd "$work" && check_lib_modules) || exit 1
    touch "$work/lib/undocumented.eigs" || exit 2
    if (cd "$work" && check_lib_modules); then exit 1; fi
    echo "SELFTEST OK: missing module caught"
    exit 0
fi
check_lib_modules
