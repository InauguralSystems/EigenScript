#!/usr/bin/env bash
# Exercise the [99u] row and the runner's final counters on a release build.
set -eu
[ "${1:-}" = "--selftest" ] || { echo "usage: $0 --selftest" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/eigs_2793.XXXXXX")
trap 'rm -rf "$work"' EXIT
bash "$root/tools/section_plan.sh" --emit-sections 99u "$work/plan.sh"
label="a module heap refusal reaches stderr"

verify_log() {
    local log=$1 verdict=$2 skips=$3
    if ! grep -Fqx "  $verdict" "$log" ||
       ! grep -Eq "^  RESULTS: [1-9][0-9]*/[1-9][0-9]* passed, 0 failed, $skips skipped$" "$log"; then
        cat "$log"
        echo "  FAIL: expected '$verdict' and $skips skipped in RESULTS"
        exit 1
    fi
}

echo "PLAN: 2"
if ! bash "$work/plan.sh" > "$work/release.log" 2>&1; then cat "$work/release.log"; exit 1; fi
verify_log "$work/release.log" "PASS: $label" 0
echo "  PASS: release verdict agrees with RESULTS"

# Sanitizer options must not suppress the heap witness.
if ! ASAN_OPTIONS=detect_leaks=1 bash "$work/plan.sh" > "$work/options.log" 2>&1; then cat "$work/options.log"; exit 1; fi
verify_log "$work/options.log" "PASS: $label" 0
echo "  PASS: sanitizer options retain the heap witness"
