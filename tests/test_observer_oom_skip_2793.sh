#!/usr/bin/env bash
# Exercise the [99u] row and the runner's final counters on a release build.
set -eu
[ "${1:-}" = "--selftest" ] || { echo "usage: $0 --selftest" >&2; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/eigs_2793.XXXXXX")
trap 'rm -rf "$work"' EXIT
bash "$root/tools/section_plan.sh" --emit-sections 99u "$work/plan.sh"
label="a fatal OOM inside the muted window still reaches stderr"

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
# Linux CI carries the measured OOM witness. macOS may accept the limit
# without enforcing it, in which case its capability skip must be counted.
if [ "$(uname -s)" = Darwin ] && grep -Fqx "  SKIP: $label (rlimit not enforced on this platform)" "$work/release.log"; then
    verify_log "$work/release.log" "SKIP: $label (rlimit not enforced on this platform)" 1
else
    verify_log "$work/release.log" "PASS: $label" 0
fi
echo "  PASS: release verdict agrees with RESULTS"

# Override only the version probe inside the generated runner. All the
# programs in [99u] still execute against the same release binary.
if ! bash -c '
    ./eigenscript() {
        if [ "${ASAN_OPTIONS:-}" = help=1 ] && [ "$1" = --version ]; then
            echo "AddressSanitizer"
        else
            command ./eigenscript "$@"
        fi
    }
    . "$0"
' "$work/plan.sh" > "$work/plant.log" 2>&1; then cat "$work/plant.log"; exit 1; fi
verify_log "$work/plant.log" "SKIP: $label (sanitizer build)" 1
echo "  PASS: forced sanitizer verdict counts as one skip"
