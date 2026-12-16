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
echo "PASS: heap budget"
