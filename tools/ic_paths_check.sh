#!/usr/bin/env bash
# Mechanical census for docs/design/ic-hit-paths.md. Keep this command in sync
# with the documented population command below.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
DOC="$ROOT/docs/design/ic-hit-paths.md"
A=$(mktemp "${TMPDIR:-/tmp}/ic-paths.actual.XXXXXX")
E=$(mktemp "${TMPDIR:-/tmp}/ic-paths.expected.XXXXXX")
trap 'rm -f "$A" "$E"' EXIT HUP INT TERM
cd "$ROOT"
{
  git grep -n -E '(ic|ce|c)->(starting_env|starting_ver|target_ver|slot_idx|walk_depth|env|version|slot|dict|hash|index)' -- src/vm.c
  git grep -n -E 'offsetof\((EnvIC|DictCacheEntry), (starting_env|starting_ver|target_ver|slot_idx|walk_depth|dict|hash|index)\)' -- src/jit.c
} | sed 's/:[0-9][0-9]*:/:/' >"$A"
sed -n '/^<!-- IC-POPULATION-BEGIN -->$/,/^<!-- IC-POPULATION-END -->$/p' "$DOC" |
  sed '1d;$d;s/^    //' >"$E"
if ! cmp -s "$A" "$E"; then
  echo "inline-cache population changed; update the table from the documented command" >&2
  diff -u "$E" "$A" || true
  exit 1
fi
hits=$(wc -l <"$A" | tr -d ' ')
rows=$(sed -n 's/^| IC-[0-9][0-9]* |.*/x/p' "$DOC" | wc -l | tr -d ' ')
[ "$hits" -gt 0 ] || { echo 'examined == 0' >&2; exit 1; }
[ "$rows" -eq 29 ] || { echo "table row count $rows != 29" >&2; exit 1; }
printf 'examined=%s hits=%s paths=%s\n' "$hits" "$hits" "$rows"
