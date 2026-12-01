#!/usr/bin/env bash
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
EIGS=${EIGS:-"$ROOT/src/eigenscript"}
. "$ROOT/tests/lsan_classify.sh"

run_one() {
    label=$1; shift
    out=$("$@" 2>&1); rc=$?
    lsan_classify "$out"
    san=$?
    if [ "$san" -eq 2 ] && [ "$rc" -eq 0 ] && printf '%s\n' "$out" | grep -q '^true$'; then
        printf 'PASS: %s\n' "$label"
    else
        printf 'FAIL: %s (rc=%s)\n%s\n' "$label" "$rc" "$out"
        return 1
    fi
}

failed=0
run_one "IC census fixture, interpreter" env EIGS_JIT_OFF=1 "$EIGS" "$ROOT/tests/ic_paths/all_paths.eigs" || failed=1
run_one "IC census fixture, native/JIT" "$EIGS" "$ROOT/tests/ic_paths/all_paths.eigs" || failed=1
run_one "native loop crosses indirect spawn" "$EIGS" "$ROOT/tests/ic_paths/indirect_spawn.eigs" || failed=1
exit "$failed"
