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
echo "PASS: heap budget"
