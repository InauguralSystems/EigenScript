#!/usr/bin/env bash
set -u
echo "PLAN: 2"
failed=0
EIGS=${EIGS:?EIGS must point to the EigenScript binary}
WORK=$(mktemp -d) || exit 1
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
    failed=1
fi

# #3414: release both importers before joining either. The first token
# fails one module body. Only a complete namespace may reach the cache.
cat >"$WORK/cstore.eigs" <<'EIG'
tok is channel of 4
EIG
cat >"$WORK/mixed.eigs" <<'EIG'
import cstore
a is 1
v is (recv of cstore.tok)[1]
if v == "bad":
    boom is [1, 2][9]
b is 2
define getb() as:
    return b
EIG
cat >"$WORK/mixed_main.eigs" <<'EIG'
import cstore
go is channel of 4
define w(n) as:
    recv of go
    try:
        import mixed
        return f"{keys of mixed} {mixed.getb of null}"
    catch e:
        return e.kind
t1 is spawn of [w, 1]
t2 is spawn of [w, 2]
send of [go, 1]
send of [go, 1]
send of [cstore.tok, "bad"]
send of [cstore.tok, "ok"]
send of [cstore.tok, "ok"]
r1 is thread_join of t1
r2 is thread_join of t2
import mixed
print of (sort of [r1, r2])
print of [keys of mixed, mixed.getb of null]
EIG

expected='["[\"cstore\", \"a\", \"v\", \"b\", \"getb\"] 2", "index_range"]
[["cstore", "a", "v", "b", "getb"], 2]'
OUT=$("$EIGS" "$WORK/mixed_main.eigs" 2>&1); RC=$?
if [ "$RC" -eq 0 ] && [ "$OUT" = "$expected" ]; then
    echo "PASS: a failed worker import leaves a complete module for the other worker and main"
else
    printf 'FAIL: concurrent import retry (rc=%s): %s\n' "$RC" "$OUT"
    failed=1
fi
exit "$failed"
