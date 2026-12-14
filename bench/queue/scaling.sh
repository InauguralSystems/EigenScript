#!/usr/bin/env bash
# Compare two input sizes on the same binary, including startup in both.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

measure() {
    local n=$1
    valgrind --tool=callgrind --callgrind-out-file="$work/$n.cg" \
        "${EIGENSCRIPT:-src/eigenscript}" bench/queue/scaling.eigs "$n" >"$work/$n.out"
    grep -qx 0 "$work/$n.out"
    awk '/^summary: [0-9]+$/ { ir=$2; rows++ }
         END { if (rows != 1 || ir <= 0) exit 1; print ir }' "$work/$n.cg" >"$work/$n.ir"
}
measure 1000
measure 2000
awk 'NR == 1 { first=$1 }
     NR == 2 { printf "Ir(1000)=%d Ir(2000)=%d growth=%.3fx\n", first, $1, $1/first
               if (2*$1 >= 5*first) exit 1 }' "$work/1000.ir" "$work/2000.ir"
