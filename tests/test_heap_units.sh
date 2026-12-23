#!/usr/bin/env bash
# The heap accounting of open source units, using the owning variant (#3182).
set -euo pipefail
# With the observer on, the compiler asks no provider. A tape changes both.
unset EIGS_OBS_FORCE EIGS_TRACE EIGS_REPLAY EIGS_REPLAY_STRICT
ROOT=$(cd "$(dirname "$0")/.." && pwd)
variant=
for candidate in "$ROOT"/build/*/eigenscript; do
    if [[ "$ROOT/src/eigenscript" -ef "$candidate" ]]; then
        variant=$(basename "$(dirname "$candidate")")
        break
    fi
done
if [[ -z "$variant" ]]; then
    variant=release
    echo "heap units: build.sh layout; separately built release-object check"
fi
make --no-print-directory -C "$ROOT" heap-units-test "HEAP_UNITS_VARIANT=$variant"
units_tmo() {
    if command -v timeout >/dev/null 2>&1; then timeout 300 "$@"
    elif command -v gtimeout >/dev/null 2>&1; then gtimeout 300 "$@"
    else "$@"
    fi
}
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
out=$d/out
rc=0
(cd "$d" && units_tmo "$ROOT/build/$variant/test_heap_units" > "$out" 2>&1) || rc=$?
cat "$out"
source "$ROOT/tests/lsan_classify.sh"
classification=0
lsan_classify "$(cat "$out")" || classification=$?
[[ "$rc" -eq 0 && "$classification" -eq 2 ]] || exit 1
[[ $(grep -Fxc 'PASS: heap source units (206 checks)' "$out") -eq 1 ]]
