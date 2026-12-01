#!/bin/sh
# Debug-only, per-row executable proof for docs/design/ic-hit-paths.md (#1686).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$ROOT"
make -j2 ichit >/dev/null
BIN=build/ichit/eigenscript
TMP=${TMPDIR:-/tmp}/eigs-ichit.$$
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
mkdir "$TMP"
TABLE=docs/design/ic-hit-paths.md

# Derive the counter population, owner (the function/emitter in column 2),
# and tier from the table.  Equal owners are siblings; no sibling list is
# maintained in this runner.
awk -F'|' '
  $2 ~ /^ IC-[0-9][0-9] / {
    id=$2; anchor=$3; tier=$5
    gsub(/^ +| +$/, "", id); gsub(/^ +| +$/, "", anchor)
    gsub(/^ +| +$/, "", tier)
    sub(/ —.*/, "", anchor)
    print id "\t" anchor "\t" tier
  }
' "$TABLE" >"$TMP/rows"
examined=$(awk 'END { print NR }' "$TMP/rows")
[ "$examined" -eq 30 ] || { echo "FAIL: expected 30 corrected hit rows, got $examined" >&2; exit 1; }

hit=0
failed=0
while IFS="$(printf '\t')" read -r id owner tier; do
    program="tests/ic_paths/$id.eigs"
    [ -f "$program" ] || { echo "FAIL: $id has no program" >&2; failed=$((failed + 1)); continue; }
    case "$tier" in
        helper) mode=helper ;;
        interpreter) mode=interpreter ;;
        *) mode=native ;;
    esac
    case "$mode" in
        helper) EIGS_IC_HELPER_ONLY=1 "$BIN" "$program" >"$TMP/out" 2>"$TMP/dump" ;;
        interpreter) EIGS_JIT_OFF=1 "$BIN" "$program" >"$TMP/out" 2>"$TMP/dump" ;;
        native) "$BIN" "$program" >"$TMP/out" 2>"$TMP/dump" ;;
    esac
    count=$(awk -v id="$id" '$1 == "IC-HITCOUNT" && $2 == id { print $3 }' "$TMP/dump")
    if [ "${count:-0}" -gt 0 ]; then hit=$((hit + 1)); else
        echo "FAIL: $id own counter did not rise" >&2; failed=$((failed + 1))
    fi
    siblings=$(awk -F'\t' -v id="$id" -v owner="$owner" '$1 != id && $2 == owner { print $1 }' "$TMP/rows")
    for sibling in $siblings; do
        sibling_count=$(awk -v id="$sibling" '$1 == "IC-HITCOUNT" && $2 == id { print $3 }' "$TMP/dump")
        if [ "${sibling_count:-0}" -ne 0 ]; then
            echo "FAIL: $id raised sibling $sibling ($owner)" >&2
            failed=$((failed + 1))
        fi
    done
done <"$TMP/rows"

# IC-01's positive row warms and hits.  This independent process reaches the
# same helper exactly once with an empty IC.  It distinguishes hit-arm
# placement from helper-entry placement.
EIGS_IC_HELPER_ONLY=1 "$BIN" tests/ic_paths/IC-01-miss.eigs >"$TMP/out" 2>"$TMP/dump"
miss_count=$(awk '$1 == "IC-HITCOUNT" && $2 == "IC-01" { print $3 }' "$TMP/dump")
if [ "${miss_count:-0}" -ne 0 ]; then
    echo "FAIL: IC-01 rose on the miss-only witness" >&2
    failed=$((failed + 1))
fi
printf 'examined=%s hit=%s failed=%s\n' "$examined" "$hit" "$failed"
[ "$failed" -eq 0 ]
