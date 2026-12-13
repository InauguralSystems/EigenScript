#!/usr/bin/env bash
set -u
if [ "${1:-}" != --selftest ]; then echo "usage: $0 --selftest" >&2; exit 2; fi
root=$(CDPATH= cd -- "$(dirname "$0")/../.." && pwd)
reader="$root/tools/phase2_cost_reference.sh"
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cost-reference-test.XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
pass=0
check_fail() { # label expected-pattern [file contents; absent when omitted]
  label=$1 pattern=$2 contents=${3+x}
  file="$tmp/$label"; [ -z "$contents" ] || printf '%s' "$3" > "$file"
  PHASE2_COST_REFERENCE_FILE="$file" "$reader" >"$tmp/out" 2>&1; rc=$?
  if [ "$rc" -eq 2 ] && grep -q "$pattern" "$tmp/out"; then echo "PASS: $label"; pass=$((pass+1));
  else echo "FAIL: $label rc=$rc expected=$pattern"; cat "$tmp/out"; exit 1; fi
}
valid=$(cat "$root/tests/phase2/cost_reference.txt")
printf '%s\n' "$valid" > "$tmp/valid"
PHASE2_COST_REFERENCE_FILE="$tmp/valid" "$reader" > "$tmp/out" || { cat "$tmp/out"; exit 1; }
[ "$(cat "$tmp/out")" = "$valid" ] || exit 1
echo 'PASS: valid named pre-number-model commit'; pass=$((pass+1))
check_fail missing 'missing or unreadable'
check_fail empty 'empty name file' ''
check_fail short 'exactly 40 lowercase hex' '123456789012345678901234567890123456789'
upper=$(printf '%s' "$valid" | tr a-f A-F); [ "$upper" != "$valid" ] || { echo "FAIL: upper: $valid has no a-f"; exit 1; }
check_fail upper 'exactly 40 lowercase hex' "$upper"
check_fail relative 'exactly 40 lowercase hex' "$(printf '%s' "$valid" | cut -c1-8)~0000000000000000000000000000001"
check_fail noncommit 'not a commit of this clone' '0000000000000000000000000000000000000000'
head=$(git -C "$root" rev-parse HEAD)
check_fail model 'already holds tests/phase2/cost_expect.txt' "$head"
# A real transport is needed to exercise shallow boundaries.
set -e
seed="$tmp/seed"
git init -q -b main "$seed"
git -C "$seed" config user.name test
git -C "$seed" config user.email test@example.invalid
mkdir -p "$seed/tools" "$seed/tests/phase2"
cp "$reader" "$seed/tools/"
commit() { git -C "$seed" add . && git -C "$seed" commit -q --allow-empty -m "$1"; }
commit root
older=$(git -C "$seed" rev-parse HEAD)
commit reference
ref=$(git -C "$seed" rev-parse HEAD)
: > "$seed/tests/phase2/cost_expect.txt"
commit declarations
commit tip
git -C "$seed" checkout -qb side "$older"
commit unrelated
side=$(git -C "$seed" rev-parse HEAD)
git -C "$seed" checkout -q main
git clone -q "file://$seed" "$tmp/full"
git clone -q --depth=1 "file://$seed" "$tmp/shallow"
git -C "$tmp/shallow" fetch -q --depth=1 origin "$ref"
printf '%s\n' "$ref" > "$tmp/name"
set +e
reader="$tmp/full/tools/phase2_cost_reference.sh"
check_fail divergent "$side.*$ref" "$side"
check_fail ancestor "$older.*$ref" "$older"
reader="$tmp/shallow/tools/phase2_cost_reference.sh"
check_fail insufficient-history 'first parent' "$ref"
git -C "$tmp/shallow" remote remove origin || exit 1
check_fail no-remote 'origin/main' "$ref"
reader="$tmp/full/tools/phase2_cost_reference.sh"
git -C "$tmp/full" fetch -q --depth=1 origin "$ref" || exit 1
actual=$(PHASE2_COST_REFERENCE_FILE="$tmp/name" "$reader") && [ "$actual" = "$ref" ] || exit 1
echo 'PASS: shallow at reference'; pass=$((pass+1))
echo "cost-reference-selftest: $pass passed, 0 failed"
