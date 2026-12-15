#!/usr/bin/env bash
# Measure each group separately on Linux x86-64 with FMA3.
set -euo pipefail
core=$(realpath "${1:?provide a CORE-MATH checkout}")
cd "$(dirname "$0")/../.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
git -C "$core" rev-parse HEAD
make build/release/eigenscript
# Preserve the release object's order and link flags for both arms.
make -s --eval='print-inputs:; @echo $(OBJ_release) > $(OUT)/objects; echo $(LIBS_release) > $(OUT)/libs' OUT="$work" print-inputs
read -ra objects < "$work/objects"
read -ra libs < "$work/libs"
ld -r "${objects[@]}" -o "$work/runtime.o"
gcc -o "$work/base" "$work/runtime.o" "${libs[@]}"

measure() {
    local stage=$1
    shift
    local program=reports/core_math/stage$stage.eigs
    local fn arm round
    local kernels=()
    : > "$work/map"
    for fn in "$@"; do
        gcc -O3 -mfma -ffp-contract=off -fPIC -c "$core/src/binary64/$fn/$fn.c" -o "$work/$fn.o"
        kernels+=("$work/$fn.o")
        echo "$fn cr_$fn" >> "$work/map"
    done
    objcopy --redefine-syms="$work/map" "$work/runtime.o" "$work/candidate.o"
    gcc -o "$work/test" "$work/candidate.o" "${kernels[@]}" "${libs[@]}"
    nm -Du "$work/test" > "$work/imports"
    for fn in "$@"; do
        if grep -E " U $fn(@|$)" "$work/imports"; then exit 1; fi
    done
    for round in 1 2 3; do
        for arm in base test; do
            valgrind -q --tool=callgrind --cache-sim=yes --I1=32768,8,64 \
                --D1=32768,8,64 --LL=8388608,16,64 --callgrind-out-file="$work/profile" \
                "$work/$arm" "$program"
            awk -v label="$stage $round $arm" '
              /^events:/ && $0 == "events: Ir Dr Dw I1mr D1mr D1mw ILmr DLmr DLmw" { ok=1 }
              /^totals:/ && ok && NF==10 {
                print label, $2, $2+$3+$4+5*($5+$6+$7)+100*($8+$9+$10)
                found=1
              }
              END { if (!found) exit 1 }' "$work/profile"
        done
    done
}

echo 'stage round arm Ir modeled-cycles'
measure 1 sin cos tan
measure 2 exp expm1 log log1p log2 log10 pow
measure 3 asin acos atan atan2
