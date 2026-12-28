#!/usr/bin/env bash
set -u
echo "PLAN: 1"
EIGS=${EIGS:?EIGS must point to the EigenScript binary}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

cat >"$WORK/two.eigs" <<'EIG'
table is buffer of 200000
second is buffer of 200000
EIG
cat >"$WORK/main.eigs" <<'EIG'
held is buffer of 200000
try:
    import two
catch e:
    print of e.kind
held is null
import two
print of (keys of two)
EIG

OUT=$(EIGS_MAX_HEAP=4194304 "$EIGS" "$WORK/main.eigs" 2>&1); RC=$?
if [ "$RC" -eq 0 ] && [ "$OUT" = $'limit\n["table", "second"]' ]; then
    echo "PASS: a failed heap-limited import can be retried after releasing memory"
else
    echo "FAIL: heap-limited import retry (rc=$RC): $OUT"
    exit 1
fi
