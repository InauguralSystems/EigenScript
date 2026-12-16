#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
bin=${1:-src/eigenscript}
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
cat > "$d/grow.eigs" <<'EIGS'
xs is []
s is "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
i is 0
loop while i < 100000000:
    xs is append of [xs, s + (str of i)]
    i is i + 1
print of "done"
EIGS
{ echo 'try:'; sed 's/^/    /' "$d/grow.eigs"; echo 'catch e:
    print of e.kind
print of "continued"'; } > "$d/caught.eigs"
export EIGS_MAX_HEAP=67108864
rc=0
"$bin" "$d/grow.eigs" > "$d/log" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -q 'heap cap exceeded' "$d/log"; then
    cat "$d/log"
    echo "unexpected heap failure status $rc"
    exit 1
fi
"$bin" "$d/caught.eigs" > "$d/out"
printf 'limit\ncontinued\n' | diff -u - "$d/out"
"$bin" tests/handles_full.eigs > "$d/out"
grep -Fx 'spawned=255 raises=45 silent=0 joined=255 bad=0' "$d/out"
"$bin" -e "print of (sandbox_run of [read_text of \"$d/grow.eigs\", 100000000, 1100000])" > "$d/out"
grep -F '"ok": false' "$d/out"
grep -F '"kind": "sandbox"' "$d/out"
grep -F 'sandbox memory budget exceeded' "$d/out"
# The number of completed appends identifies the crossing. A successful
# replay exit alone cannot detect a limit delivered on a different append.
cat > "$d/cross.eigs" <<'EIGS'
xs is []
i is 0
try:
    loop while i < 100000000:
        xs is append of [xs, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" + (str of i)]
        i is i + 1
catch e:
    print of e.kind
print of i
EIGS
export EIGS_MAX_HEAP=16777216
"$bin" "$d/cross.eigs" > "$d/plain"
grep -Fxq limit "$d/plain"
grep -Eq '^[1-9][0-9]*$' "$d/plain"
EIGS_TRACE="$d/run.tape" "$bin" "$d/cross.eigs" > "$d/record"
test -s "$d/run.tape"
EIGS_REPLAY="$d/run.tape" "$bin" "$d/cross.eigs" > "$d/replay"
diff -u "$d/record" "$d/replay"
diff -u "$d/plain" "$d/record"
# A caught missing input must still fail a strict harness. The tape above
# has no N records. Lenient replay keeps the catchable io error.
cat > "$d/missing.eigs" <<'EIGS'
try:
    print of (read_text of "unused")
catch e:
    print of e.kind
EIGS
EIGS_REPLAY="$d/run.tape" EIGS_REPLAY_STRICT=0 "$bin" "$d/missing.eigs" > "$d/out"
grep -Fxq io "$d/out"
rc=0
EIGS_REPLAY="$d/run.tape" EIGS_REPLAY_STRICT=1 "$bin" "$d/missing.eigs" > "$d/out" 2> "$d/err" || rc=$?
test "$rc" = 3
grep -Fq 'no matching recorded N value' "$d/err"

# Sample often enough to cross within one encoder buffer of the limit,
# without writing a 64 KiB record for every append. The quotes alone
# push this value into a continuation record.
printf '%65536s' '' | tr ' ' y > "$d/mid.txt"
cat > "$d/large.eigs" <<EIGS
xs is []
i is 0
try:
    loop while i < 100000000:
        if (i % 128) == 0:
            t is read_text of "$d/mid.txt"
        xs is append of [xs, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" + (str of i)]
        i is i + 1
catch e:
    print of e.kind
    print of e.message
print of i
EIGS
"$bin" "$d/large.eigs" > "$d/plain"
grep -Fxq limit "$d/plain"
grep -Fxq 'heap cap exceeded' "$d/plain"
grep -Eq '^[1-9][0-9]*$' "$d/plain"
EIGS_TRACE="$d/large.tape" "$bin" "$d/large.eigs" > "$d/record"
grep -Eq '^N [0-9]+ read_text=@65538:' "$d/large.tape"
diff -u "$d/plain" "$d/record"
EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/large.tape" "$bin" "$d/large.eigs" > "$d/replay"
diff -u "$d/plain" "$d/replay"
echo "PASS: heap budget"
