#!/usr/bin/env bash
# Mechanical census for docs/design/ic-hit-paths.md. Keep this command in sync
# with the documented population command below.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
DOC="$ROOT/docs/design/ic-hit-paths.md"
A=$(mktemp "${TMPDIR:-/tmp}/ic-paths.actual.XXXXXX")
E=$(mktemp "${TMPDIR:-/tmp}/ic-paths.expected.XXXXXX")
IDS=$(mktemp "${TMPDIR:-/tmp}/ic-paths.ids.XXXXXX")
VM=$(mktemp "${TMPDIR:-/tmp}/ic-paths.vm.XXXXXX")
JIT=$(mktemp "${TMPDIR:-/tmp}/ic-paths.jit.XXXXXX")
trap 'rm -f "$A" "$E" "$IDS" "$VM" "$JIT"' EXIT HUP INT TERM
cd "$ROOT"
# Include pointer members, array members of DictCacheEntry, emitted offsetof
# reads, and every published dict-cache layout value consumed by the emitter.
vm_rc=0
git -c safe.directory='*' grep -n -E '(ic|ce|c)->(starting_env|starting_ver|parent_ver|target_ver|slot_idx|walk_depth|env|version|slot|dict|hash|index)|ce\[[^]]+\]\.(dict|hash|index)' -- src/vm.c src/vm_internal.h src/vm_jit.c >"$VM" || vm_rc=$?
if [ "$vm_rc" -gt 1 ]; then
  echo 'git grep failed while deriving inline-cache population (VM sources)' >&2
  exit 1
fi
jit_rc=0
git -c safe.directory='*' grep -n -E 'offsetof\((EnvIC|DictCacheEntry), (starting_env|starting_ver|parent_ver|target_ver|slot_idx|walk_depth|dict|hash|index)\)|g_layout\.(off_dcache_(dict|hash|index)|dcache_mask|dcache_ways|g_dict_cache_tpoff|sizeof_dcache_entry)' -- src/jit.c >"$JIT" || jit_rc=$?
if [ "$jit_rc" -gt 1 ]; then
  echo 'git grep failed while deriving inline-cache population (src/jit.c)' >&2
  exit 1
fi
cat "$VM" "$JIT" | sed 's/:[0-9][0-9]*:/:/' >"$A"
[ -s "$A" ] || { echo 'examined == 0' >&2; exit 1; }
sed -n '/^<!-- IC-POPULATION-BEGIN -->$/,/^<!-- IC-POPULATION-END -->$/p' "$DOC" |
  sed '1d;$d;s/^    //;s/ | IC-[0-9][0-9]*\(,IC-[0-9][0-9]*\)*$//;s/ | EXCLUDED (miss-path insertion)$//' >"$E"
if ! cmp -s "$A" "$E"; then
  echo "inline-cache population changed; update the table and its path-id mapping" >&2
  diff -u "$E" "$A" || true
  exit 1
fi
# Compare the stable IDs attached to concrete population lines with the table,
# rather than separately asserting a constant row count.
sed -n '/^<!-- IC-POPULATION-BEGIN -->$/,/^<!-- IC-POPULATION-END -->$/p' "$DOC" |
  sed -n 's/.* | \(IC-[0-9][0-9]*\(,IC-[0-9][0-9]*\)*\)$/\1/p' |
  tr ',' '\n' | sort -u >"$IDS"
sed -n 's/^| \(IC-[0-9][0-9]*\) |.*/\1/p' "$DOC" | sort -u >"$E"
if ! cmp -s "$E" "$IDS"; then
  echo "population path IDs do not equal table path IDs" >&2
  diff -u "$E" "$IDS" || true
  exit 1
fi
excluded=$(sed -n '/^<!-- IC-POPULATION-BEGIN -->$/,/^<!-- IC-POPULATION-END -->$/p' "$DOC" | grep -c ' | EXCLUDED (miss-path insertion)$' || true)
examined=$(wc -l <"$A" | tr -d ' ')
hits=$((examined - excluded))
rows=$(wc -l <"$E" | tr -d ' ')
[ "$hits" -gt 0 ] || { echo 'examined == 0' >&2; exit 1; }
printf 'examined=%s hits=%s paths=%s excluded=%s\n' "$examined" "$hits" "$rows" "$excluded"
