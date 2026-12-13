#!/usr/bin/env bash
# Print the single pre-number-model commit used by the bench cost gate.
set -u
root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
name_file=${PHASE2_COST_REFERENCE_FILE:-$root/tests/phase2/cost_reference.txt}
[ -r "$name_file" ] || { echo "phase2-cost-reference: FAIL: missing or unreadable name file: $name_file" >&2; exit 2; }
sha=$(cat "$name_file")
[ -n "$sha" ] || { echo "phase2-cost-reference: FAIL: empty name file: $name_file" >&2; exit 2; }
[ "${#sha}" -eq 40 ] || {
  echo "phase2-cost-reference: FAIL: name must be exactly 40 lowercase hex digits" >&2; exit 2; }
case "$sha" in *[!0-9a-f]*)
  echo "phase2-cost-reference: FAIL: name must be exactly 40 lowercase hex digits" >&2; exit 2;; esac
[ "${1:-}" = --fetch-name ] && { printf '%s\n' "$sha"; exit 0; }
[ "$#" -eq 0 ] || { echo "phase2-cost-reference: FAIL: usage: $0 [--fetch-name]" >&2; exit 2; }
git -C "$root" cat-file -e "$sha^{commit}" 2>/dev/null || {
  echo "phase2-cost-reference: FAIL: named object is not a commit of this clone: $sha" >&2; exit 2; }
if git -C "$root" cat-file -e "$sha:tests/phase2/cost_expect.txt" 2>/dev/null; then
  echo "phase2-cost-reference: FAIL: named commit already holds tests/phase2/cost_expect.txt: $sha" >&2; exit 2
fi
# A shallow boundary looks like an addition of every surviving file.
# Require the actual parent, even when the named object was fetched separately.
additions=$(git -C "$root" log --first-parent --no-renames --diff-filter=A --format=%H \
    refs/remotes/origin/main -- tests/phase2/cost_expect.txt) || {
  echo "phase2-cost-reference: FAIL: cannot read origin/main history" >&2; exit 2; }
[ -n "$additions" ] || {
  echo "phase2-cost-reference: FAIL: no addition of cost_expect.txt on origin/main" >&2; exit 2; }
adder=$(printf '%s\n' "$additions" | tail -1)
expected=$(git -C "$root" rev-parse --verify -q "$adder^1") || {
  echo "phase2-cost-reference: FAIL: missing first parent of $adder; fetch origin/main history" >&2; exit 2; }
[ "$sha" = "$expected" ] || {
  echo "phase2-cost-reference: FAIL: named $sha, expected $expected" >&2; exit 2; }
printf '%s\n' "$sha"
