#!/bin/sh
# Debug-only executable proof for docs/design/ic-hit-paths.md (#1686).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$ROOT"
make -j2 ichit >/dev/null
BIN=build/ichit/eigenscript
TMP=${TMPDIR:-/tmp}/eigs-ichit.$$
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
mkdir "$TMP"
# These programs are the table's derived population: the broad JIT corpus,
# interpreter/native fused paths, and the by-name local arms.
programs='tests/test_jit_paths.eigs tests/ic_paths/all_paths.eigs tests/ic_paths/counter_rows.eigs'
: >"$TMP/all"
for p in $programs; do
    "$BIN" "$p" >"$TMP/out" 2>"$TMP/err"
    sed -n 's/^IC-HITCOUNT /IC-HITCOUNT /p' "$TMP/err" >>"$TMP/all"
done
# Force the emitted guards down their real slow edges; after the first miss,
# subsequent calls prove the helper's own hit arm (rather than call entry).
EIGS_IC_HELPER_ONLY=1 "$BIN" tests/test_jit_paths.eigs >"$TMP/out" 2>"$TMP/err"
sed -n 's/^IC-HITCOUNT /IC-HITCOUNT /p' "$TMP/err" >>"$TMP/all"
examined=31
hit=0
failed=0
i=1
while [ "$i" -le 31 ]; do
    id=$(printf 'IC-%02d' "$i")
    total=$(awk -v id="$id" '$2 == id { n += $3 } END { print n + 0 }' "$TMP/all")
    if [ "$total" -gt 0 ]; then
        hit=$((hit + 1))
    else
        echo "FAIL: $id counter no row raises" >&2
        failed=$((failed + 1))
    fi
    i=$((i + 1))
done
printf 'examined=%s hit=%s failed=%s\n' "$examined" "$hit" "$failed"
[ "$failed" -eq 0 ]
