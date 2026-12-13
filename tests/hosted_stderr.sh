#!/usr/bin/env bash
# Compare files directly, since shell variables discard interior zeroes.
set -eu
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
cat >"$dir/program.eigs" <<'PROGRAM'
print of "out1"
ewrite of "a\0b"
ewrite of ""
eprint of "c"
print of "out2"
eprint of "done"
PROGRAM
printf 'out1\nout2\n' >"$dir/out"
printf 'a\000bc\ndone\n' >"$dir/err"
printf 'out1\na\000bc\nout2\ndone\n' >"$dir/both"
for mode in EIGS_TRACE EIGS_REPLAY; do
    env "$mode=$dir/separate" "$1" "$dir/program.eigs" >"$dir/one" 2>"$dir/two"
    cmp "$dir/out" "$dir/one"
    cmp "$dir/err" "$dir/two"
    env "$mode=$dir/merged" "$1" "$dir/program.eigs" >"$dir/log" 2>&1
    cmp "$dir/both" "$dir/log"
done
echo 'Hosted stderr checks passed'
