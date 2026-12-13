#!/bin/sh
# Debug-only, per-row executable proof for docs/design/ic-hit-paths.md (#1686).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
cd "$ROOT"
make -j2 ichit >/dev/null
make diagnostic-flags-ichit
BIN=build/ichit/eigenscript
TMP=${TMPDIR:-/tmp}/eigs-ichit.$$
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
mkdir "$TMP"
TABLE=docs/design/ic-hit-paths.md

# Derive the counter population, tier, and explicit legitimate co-hits from
# the table. Function membership and siblings reached through inline wrappers come from a lexical
# parse of the C sources, rather than from prose owner labels.
awk -F'|' '
  $2 ~ /^ IC-[0-9][0-9] / {
    id=$2; tier=$5; also=$10
    gsub(/^ +| +$/, "", id)
    gsub(/^ +| +$/, "", tier)
    gsub(/^ +| +$/, "", also); sub(/ —.*/, "", also)
    print id "\t" tier "\t" also
  }
' "$TABLE" >"$TMP/rows"
python3 tools/ic_hitcount_siblings.py >"$TMP/siblings"
examined=$(awk 'END { print NR }' "$TMP/rows")
[ "$examined" -eq 31 ] || { echo "FAIL: expected 31 corrected hit rows, got $examined" >&2; exit 1; }

hit=0
failed=0
sibling_assertions=0
while IFS="$(printf '\t')" read -r id tier also; do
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
        native)
            case "$id" in
                IC-11) EIGS_IC_FORCE_SET_PATH=11 "$BIN" "$program" >"$TMP/out" 2>"$TMP/dump" ;;
                IC-12) EIGS_IC_FORCE_SET_PATH=12 "$BIN" "$program" >"$TMP/out" 2>"$TMP/dump" ;;
                *) "$BIN" "$program" >"$TMP/out" 2>"$TMP/dump" ;;
            esac
            ;;
    esac
    count=$(awk -v id="$id" '$1 == "IC-HITCOUNT" && $2 == id { print $3 }' "$TMP/dump")
    if [ "${count:-0}" -gt 0 ]; then hit=$((hit + 1)); else
        echo "FAIL: $id own counter did not rise" >&2; failed=$((failed + 1))
    fi
    siblings=$(awk -F'\t' -v id="$id" '$1 == id { print $2 }' "$TMP/siblings")
    for sibling in $siblings; do
        case " $also " in *" $sibling "*) continue ;; esac
        sibling_assertions=$((sibling_assertions + 1))
        sibling_count=$(awk -v id="$sibling" '$1 == "IC-HITCOUNT" && $2 == id { print $3 }' "$TMP/dump")
        if [ "${sibling_count:-0}" -ne 0 ]; then
            echo "FAIL: $id raised sibling $sibling" >&2
            failed=$((failed + 1))
        fi
    done
done <"$TMP/rows"
[ "$sibling_assertions" -gt 0 ] || { echo "FAIL: no sibling assertions ran" >&2; failed=$((failed + 1)); }

# IC-01's positive row warms and hits.  This independent process reaches the
# same helper exactly once with an empty IC.  It distinguishes hit-arm
# placement from helper-entry placement.
EIGS_IC_HELPER_ONLY=1 "$BIN" tests/ic_paths/IC-01-miss.eigs >"$TMP/out" 2>"$TMP/dump"
miss_count=$(awk '$1 == "IC-HITCOUNT" && $2 == "IC-01" { print $3 }' "$TMP/dump")
if [ "${miss_count:-0}" -ne 0 ]; then
    echo "FAIL: IC-01 rose on the miss-only witness" >&2
    failed=$((failed + 1))
fi
# The native cache accepts two kinds of receivers. A local-only fixture
# cannot establish that a stack receiver reaches the same cache hit.
"$BIN" tests/ic_paths/stack-dot.eigs >"$TMP/out" 2>"$TMP/dump"
if ! grep -qx '199' "$TMP/out"; then
    echo "FAIL: stack receiver did not preserve the assigned value" >&2
    failed=$((failed + 1))
fi
for id in IC-27 IC-28; do
    count=$(awk -v id="$id" '$1 == "IC-HITCOUNT" && $2 == id { print $3 }' "$TMP/dump")
    if [ "${count:-0}" -eq 0 ]; then
        echo "FAIL: no $id hit with a stack receiver" >&2
        failed=$((failed + 1))
    fi
done
printf 'examined=%s hit=%s failed=%s sibling_assertions=%s\n' "$examined" "$hit" "$failed" "$sibling_assertions"
[ "$failed" -eq 0 ]
