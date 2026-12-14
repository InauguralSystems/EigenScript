#!/bin/bash
WERROR_FLAGS_FILE="$(dirname "$0")/../tools/werror_flags.txt"
. "$(dirname "$0")/../tools/read_werror_flags.sh" || exit 1
# Two-file amalgamation drop-in (#397): a fresh directory containing ONLY the
# two generated files (eigenscript_all.c + eigs_embed.h) plus a tiny host
# builds with `cc` alone — no -I, no -D, no source list — and runs eval. This
# is the Lua-grade "copy two files, call eigs_open" acceptance.
set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$TESTS_DIR/.."
CC="${CC:-cc}"
PASS=0; FAIL=0
pass(){ echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail(){ echo "  FAIL: $1"; FAIL=$((FAIL + 1)); }

echo "=== amalgamation drop-in ==="
( cd "$ROOT" && bash tools/amalgamate.sh build ) >/dev/null 2>&1
if [ -f "$ROOT/build/eigenscript_all.c" ] && [ -f "$ROOT/build/eigs_embed.h" ]; then
    pass "amalgamate.sh emits eigenscript_all.c + eigs_embed.h"
else
    fail "amalgamation files missing"; echo "Results: $PASS passed, $((FAIL + 1)) failed"; exit 1
fi

WORK=$(mktemp -d)
cp "$ROOT/build/eigenscript_all.c" "$ROOT/build/eigs_embed.h" "$WORK/"
cat > "$WORK/host.c" <<'EOF'
#include <stdio.h>
#include "eigs_embed.h"
int main(int argc, char **argv) {
    EigsState *st = eigs_open();
    eigs_eval_string("print of (6 * 7)\n");
    if (eigs_has_error()) { printf("ERR: %s\n", eigs_last_error_message()); return 1; }
    if (argc == 2) {
        EigsValue *value = eigs_eval_file(argv[1]);
        if (eigs_has_error()) { printf("ERR: %s\n", eigs_last_error_message()); return 1; }
        if (value) eigs_value_release(value);
    }
    eigs_close(st);
    printf("host ok\n");
    return 0;
}
EOF

# `cc` ALONE from the fresh dir: no -I (headers are inlined / in cwd), no -D
# (extensions default off inside the amalgamation), no source list.
if ( cd "$WORK" && "$CC" $WERROR_FLAGS -O2 host.c eigenscript_all.c -lm -lpthread -o host ) 2>"$WORK/cc.err"; then
    pass "fresh dir builds with cc alone (no -I, no -D, no source list)"
else
    fail "compile failed"; head -5 "$WORK/cc.err"
fi

# Embedders also use debug and lightly optimized builds (#1775). A successful
# compiler exit alone does not reject warnings at all three optimization levels.
for opt in 0 1 2; do
    if ( cd "$WORK" && LC_ALL=C "$CC" -Wall -Wextra $WERROR_FLAGS -O"$opt" \
        -c eigenscript_all.c -o "amalgamation-O$opt.o" ) >"$WORK/O$opt.err" 2>&1; then
        if grep -q 'warning:' "$WORK/O$opt.err"; then
            fail "amalgamation emits warnings at -O$opt"
            cat "$WORK/O$opt.err"
        else
            pass "amalgamation compiles warning-free at -O$opt"
        fi
    else
        fail "amalgamation compile failed at -O$opt"
        cat "$WORK/O$opt.err"
    fi
done

OUT=$("$WORK/host" 2>&1 || true)
if echo "$OUT" | grep -qx "42"; then pass "embedded eval runs (6 * 7 = 42)"; else fail "eval output wrong: $OUT"; fi
if echo "$OUT" | grep -q "host ok"; then pass "host completes cleanly"; else fail "host did not complete"; fi

# The host was compiled without -DEIGENSCRIPT_VERSION. A package pinned
# to this release must still import, even outside the source tree.
mkdir -p "$WORK/eigs_modules/pinned" || exit 1
printf '{"requires":{"eigenscript":"=%s"}}\n' "$(cat "$ROOT/VERSION")" >"$WORK/eigs_modules/pinned/eigs.json"
echo 'answer is 43' >"$WORK/eigs_modules/pinned/pinned.eigs"
printf 'import pinned\nprint of pinned.answer\n' >"$WORK/main.eigs"
if PKG_OUT=$("$WORK/host" "$WORK/main.eigs" 2>&1) && grep -qx '43' <<< "$PKG_OUT"; then
    pass "embedded package sees the runtime version"
else
    fail "embedded package version check: $PKG_OUT"
fi

# alloc.c is emitted before several runtime units.  Its implementation must
# not leave the header's free-accounting macro undefined for those later files,
# or eigs_close() releases bypass the tracker in the single translation unit.
STATS_OUT=$(EIGS_ALLOC_STATS=1 "$WORK/host" 2>&1 || true)
if echo "$STATS_OUT" | grep -Eq '^eigs-alloc-stats: cumulative=[0-9]+ live=0 peak=[0-9]+ tracked=0$'; then
    pass "amalgamation teardown accounts for all tracked releases"
else
    fail "amalgamation allocation accounting did not return to zero: $STATS_OUT"
fi

# Force the checked allocator's overflow path without exhausting the machine
# or relying on virtual address limits. A normal exit would run the sentinel.
cat > "$WORK/oom.c" <<'EOF'
#include <stdint.h>
#include <stdlib.h>
void *xmalloc_array(size_t, size_t);
static void sentinel(void) { _Exit(99); }
int main(void) {
    if (atexit(sentinel)) return 1;
    xmalloc_array(SIZE_MAX, 2);
    return 0;
}
EOF
if ( cd "$WORK" && "$CC" $WERROR_FLAGS oom.c amalgamation-O0.o -lm -lpthread -o oom ); then
    OOM_OUT=$(EIGS_ALLOC_STATS=1 "$WORK/oom" 2>&1)
    OOM_RC=$?
    if [ "$OOM_RC" -eq 71 ] && grep -q '^eigenscript: out of memory' <<< "$OOM_OUT"; then
        pass "hard allocation failure reports and exits without teardown"
    else
        fail "allocation failure rc=$OOM_RC output=$OOM_OUT"
    fi
else
    fail "allocation failure probe did not build"
fi

rm -rf "$WORK"
echo ""
echo "Results: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
