#!/usr/bin/env bash
# #2644: exercise the actual Pages command with emcc and a tiny source set.
set -euo pipefail
cd "$(dirname "$0")/.."
WERROR_FLAGS_FILE=tools/werror_flags.txt
. tools/read_werror_flags.sh
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
mkdir "$scratch"/{src,web,tools}
cp tools/float_int_{capture.sh,census.py,targets.py} "$scratch/tools/"
cp src/float_int.{c,h} src/int_narrow.h "$scratch/src/"
cd "$scratch"
export CC_GUARD_LOG="$scratch/guard.log"
printf 'print-EMBED_SOURCES:\n\t@echo src/float_int.c src/vm.c\n' > Makefile
echo 'int wasm_entry(void) { return 0; }' >web/eigs_wasm.c
echo 'int example(int x) { return x; }' >src/vm.c

# A clean replay must succeed first. Then mutate one property at a time
# and require the specific diagnostic, so an unrelated exit cannot pass.
reject() {
    local diagnostic=$1
    if python3 -B tools/float_int_targets.py --check-emcc >result 2>&1; then
        echo "unexpected success, wanted $diagnostic" >&2
        cat result >&2
        exit 1
    fi
    grep -Fq "$diagnostic" result || { cat result >&2; exit 1; }
}

(
    . tools/float_int_capture.sh
    emcc $WERROR_FLAGS -c src/float_int.c src/vm.c web/eigs_wasm.c
    python3 -B tools/float_int_targets.py --check-emcc
    cp src/vm.c clean.c
    cat >src/vm.c <<'C'
#ifdef __EMSCRIPTEN__
# define NUMBER (x * 0.5)
#else
# define NUMBER x
#endif
int example(int x) { return NUMBER; }
C
    reject 'outside=1'
    grep -Fq '"function": "example"' result
    echo '#error missing AST' >src/vm.c
    reject 'incomplete=3'
    grep -Fq 'missing AST' result
    mv clean.c src/vm.c
    mv src/float_int.c core.c
    echo 'int no_helpers;' >src/float_int.c
    reject 'units=3/3 core=0 outside=0'
    mv core.c src/float_int.c
    printf 'print-EMBED_SOURCES:\n\t@echo src/float_int.c src/vm.c src/omitted.c\n' > Makefile
    reject 'input mismatch: missing='
    grep -Fq 'src/omitted.c' result
    printf 'truncated' >"$FLOAT_INT_TRACE/argv.partial"
    reject 'truncated compiler arguments'
)
echo 'emcc census: clean control passed and 5 faults detected'
