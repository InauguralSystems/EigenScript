#!/bin/bash
WERROR_FLAGS_FILE="$(dirname "$0")/../tools/werror_flags.txt"
. "$(dirname "$0")/../tools/read_werror_flags.sh" || exit 1
# Regression guard for the builtin-return ref-protocol leak (fixed in 2f1e993).
#
# Pre-fix, every fresh-return builtin (range/make_str/keys/...) got an
# unconditional +1 ref via CASE(CALL) VAL_BUILTIN's compensating incref,
# leaking one Value (plus contents) per call. `for i in range of 1M`
# silently retained ~80MB.
#
# This script rebuilds eigenscript with AddressSanitizer (+leak detector)
# and runs three loops that exercise the once-leaky paths:
#   - `range` (fresh allocation)
#   - `make_str` (fresh allocation)
#   - `keys`     (fresh allocation)
# A regression would surface as a per-iteration "direct leak" in the
# ASan summary. We assert no per-iteration leaks of make_list/make_str
# escape the loop.
#
# Skips cleanly only if a compiler probe proves the toolchain lacks ASan
# support.  Source discovery and the real build are gate failures.

set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$TESTS_DIR/.." && pwd)"
SRC="$ROOT/src"
SELF="$TESTS_DIR/$(basename "$0")"
MAKE_CMD=${EIGS_LEAK_GUARD_MAKE:-make}
CC_CMD=${EIGS_LEAK_GUARD_CC:-gcc}
RANGE_FRAMES='make_list|make_list_for_overwrite|make_list_with_storage|builtin_range'

PASS=0
FAIL=0
ok()   { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1${2:+ ($2)}"; FAIL=$((FAIL+1)); }

# Count LeakSanitizer allocation blocks that contain a matching stack frame.
# The report header and frame are deliberately matched as separate lines.
lsan_count_leak_blocks() { # $1 = combined output, $2 = frame-name ERE
    printf '%s\n' "$1" | LC_ALL=C awk -v frame_re="$2" '
        function finish_block() {
            if (in_leak && matched) count++
            in_leak = 0
            matched = 0
        }
        /^(Direct|Indirect) leak of [0-9]+ byte\(s\) in [0-9]+ object\(s\) allocated from:[[:space:]]*$/ {
            finish_block(); in_leak = 1; next
        }
        in_leak && /^[[:space:]]*#[0-9]+ / {
            if ($0 ~ (" in (" frame_re ")([[:space:]]|$)")) matched = 1
            next
        }
        in_leak && /^[[:space:]]*$/ { finish_block(); next }
        END { finish_block(); print count + 0 }
    '
}

# Probe ASan availability before the planted setup-failure checks.  Otherwise
# each child takes the normal skip path when the configured compiler has no
# sanitizer support, and the parent misreports that skip as a failed plant.
if ! echo 'int main(void){return 0;}' | "$CC_CMD" $WERROR_FLAGS -fsanitize=address -x c - -o /tmp/eigs_asan_probe 2>/dev/null; then
    echo "  SKIP: AddressSanitizer not available in this toolchain"
    echo "Leak Guard: 0 passed, 0 failed (skipped)"
    rm -f /tmp/eigs_asan_probe
    exit 0
fi
rm -f /tmp/eigs_asan_probe

# AddressSanitizer and LeakSanitizer are separate runtime capabilities.
# compiler-rt on macOS arm64 accepts -fsanitize=address, but aborts when
# detect_leaks=1 is requested. Probe LSan itself so the ASan half still runs.
cat >/tmp/eigs_lsan_probe.c <<'EOF'
#include <stdlib.h>
int main(void) { volatile void *p = malloc(17); (void)p; return 0; }
EOF
LSAN_AVAILABLE=0
if "$CC_CMD" $WERROR_FLAGS -fsanitize=address -fno-omit-frame-pointer \
        /tmp/eigs_lsan_probe.c -o /tmp/eigs_lsan_probe 2>/dev/null; then
    LSAN_PROBE_OUT=$(ASAN_OPTIONS="detect_leaks=1:print_summary=1" \
        /tmp/eigs_lsan_probe 2>&1); LSAN_PROBE_RC=$?
    if [ "$LSAN_PROBE_RC" -ne 0 ] && printf '%s\n' "$LSAN_PROBE_OUT" | \
            grep -q 'LeakSanitizer: detected memory leaks'; then
        LSAN_AVAILABLE=1
    fi
fi
rm -f /tmp/eigs_lsan_probe /tmp/eigs_lsan_probe.c
[ "${EIGS_LEAK_GUARD_FORCE_NO_LSAN:-0}" = 1 ] && LSAN_AVAILABLE=0

# Prove that the two setup failures stay failures rather than being mistaken
# for an unavailable sanitizer.  The children stop at the planted fault, so
# these checks do not duplicate the expensive leak-guard build or loops.
if [ "${EIGS_LEAK_GUARD_SELFTEST_CHILD:-0}" != 1 ]; then
    SELFTEST_DIR=$(mktemp -d "$TESTS_DIR/.leak_guard_selftest.XXXXXX") || {
        fail "could not create leak-guard plant directory"
        exit 1
    }
    trap 'rm -rf "$SELFTEST_DIR"' EXIT HUP INT TERM

    cat >"$SELFTEST_DIR/empty-make" <<'EOF'
#!/bin/sh
exit 0
EOF
    chmod +x "$SELFTEST_DIR/empty-make"
    EMPTY_OUT=$(EIGS_LEAK_GUARD_SELFTEST_CHILD=1 \
        EIGS_LEAK_GUARD_MAKE="$SELFTEST_DIR/empty-make" \
        bash "$SELF" 2>&1)
    EMPTY_RC=$?
    if [ "$EMPTY_RC" -ne 0 ] && printf '%s\n' "$EMPTY_OUT" | grep -qF "FAIL: make print-SOURCES returned an empty source list"; then
        ok "plant: empty SOURCES is a named failure"
    else
        fail "plant: empty SOURCES was not a named failure" "rc=$EMPTY_RC"
    fi

    cat >"$SELFTEST_DIR/failing-cc" <<'EOF'
#!/bin/sh
case " $* " in
    *' -x c - '*) exec gcc "$@" ;;
    *) echo "planted ASan build failure" >&2; exit 42 ;;
esac
EOF
    chmod +x "$SELFTEST_DIR/failing-cc"
    BUILD_OUT=$(EIGS_LEAK_GUARD_SELFTEST_CHILD=1 \
        EIGS_LEAK_GUARD_CC="$SELFTEST_DIR/failing-cc" \
        bash "$SELF" 2>&1)
    BUILD_RC=$?
    if [ "$BUILD_RC" -ne 0 ] && printf '%s\n' "$BUILD_OUT" | grep -qF "FAIL: ASan leak-guard build failed"; then
        ok "plant: failed ASan build is a named failure"
    else
        fail "plant: failed ASan build was not a named failure" "rc=$BUILD_RC"
    fi

    # #2096: a LeakSanitizer header and its allocation frame are separate
    # lines.  Keep both a clean control (a frame name outside a leak block)
    # and one recorded leak block for every guarded builtin shape.
    CLEAN_REPORT='ordinary program output
    #1 0x1 in make_list src/value.c:10
    #2 0x2 in make_str src/value.c:20
    #3 0x3 in builtin_keys src/builtins.c:30
    #4 0x4 in make_list_for_overwrite src/eigenscript.c:40

Direct leak of 80 byte(s) in 1 object(s) allocated from:
    #0 0x0 in make_list_heap src/eigenscript.c:50'
    for SPEC in "$RANGE_FRAMES,range" 'make_str,make_str' 'make_list|builtin_keys,keys'; do
        FRAME_RE=${SPEC%%,*}
        LABEL=${SPEC##*,}
        PLANT_FRAMES=$LABEL
        [ "$LABEL" = range ] && PLANT_FRAMES='make_list make_list_for_overwrite make_list_with_storage builtin_range'
        [ "$LABEL" = keys ] && PLANT_FRAMES=builtin_keys
        CLEAN_COUNT=$(lsan_count_leak_blocks "$CLEAN_REPORT" "$FRAME_RE")
        if [ "$CLEAN_COUNT" -eq 0 ]; then
            ok "control: $LABEL frame without a leak header stays clean"
        else
            fail "control: $LABEL false leak" "$CLEAN_COUNT leak block(s)"
        fi

        PLANTED_REPORT='ERROR: LeakSanitizer: detected memory leaks'
        EXPECTED_COUNT=0
        for PLANT_FRAME in $PLANT_FRAMES; do
            PLANTED_REPORT="$PLANTED_REPORT

Direct leak of 80 byte(s) in 1 object(s) allocated from:
    #0 0x0 in calloc sanitizer_common_interceptors.inc:1
    #1 0x1 in $PLANT_FRAME src/builtins.c:10"
            EXPECTED_COUNT=$((EXPECTED_COUNT + 1))
        done
        PLANTED_COUNT=$(lsan_count_leak_blocks "$PLANTED_REPORT" "$FRAME_RE")
        if [ "$PLANTED_COUNT" -eq "$EXPECTED_COUNT" ]; then
            ok "plant: $LABEL leak makes its guard fail"
        else
            fail "plant: $LABEL leak passed its guard" "matcher reported $PLANTED_COUNT of $EXPECTED_COUNT leak blocks"
        fi
    done

    rm -rf "$SELFTEST_DIR"
    trap - EXIT HUP INT TERM
    if [ "${1:-}" = "--selftest" ]; then
        echo "Leak Guard Selftest: $PASS passed, $FAIL failed"
        [ "$FAIL" -eq 0 ]
        exit $?
    fi
fi

ASAN_BIN=/tmp/eigs_leak_guard
ASAN_LOG=/tmp/eigs_leak_guard.log

# Build a minimal ASan binary mirroring build.sh flags. Derive the source
# list from the Makefile's canonical SOURCES (via `make print-SOURCES`) rather
# than hardcoding it — a hand-copied list drifts silently every time the
# runtime grows (state.c/eigs_embed.c were missed across 0.15.0; see #223).
# SOURCES is the minimal runtime + main.c: it already excludes ext_*/model_*
# and the standalone-main tools (eigenlsp, jit_smoke) that define their own main().
cd "$ROOT" || { echo "  FAIL: cannot cd to $ROOT"; exit 1; }
SRCS=$("$MAKE_CMD" --no-print-directory -s print-SOURCES 2>/dev/null)
if [ -z "$SRCS" ]; then
    fail "make print-SOURCES returned an empty source list"
    echo "Leak Guard: $PASS passed, $FAIL failed"
    exit 1
fi
# #1340: every word is a source file. Under an inherited MAKEFLAGS=w the list
# carried make's "Entering directory" banner, the build failed and the section
# SKIPPED green below.
for w in $SRCS; do case "$w" in *.c) ;; *)
    echo "  FAIL: print-SOURCES gave a word that is not a .c file: '$w' (#1340)"
    echo "Leak Guard: 0 passed, 1 failed"
    exit 1 ;; esac; done

if ! "$CC_CMD" $WERROR_FLAGS -O1 -g -fsanitize=address -fno-omit-frame-pointer \
        -DEIGENSCRIPT_EXT_HTTP=0 -DEIGENSCRIPT_EXT_DB=0 \
        '-DEIGENSCRIPT_VERSION="leak_guard"' \
        $SRCS -o $ASAN_BIN -lm -lpthread 2>$ASAN_LOG; then
    fail "ASan leak-guard build failed" "see $ASAN_LOG"
    echo "Leak Guard: $PASS passed, $FAIL failed"
    exit 1
fi

# Each block runs a small loop exercising a once-leaky fresh-allocation
# builtin. Pre-fix, a 10K loop would leak ~10K Values; ASan would report
# many "direct leak" lines pinned to make_list/make_str.
TMP=/tmp/eigs_leak_guard_script.eigs

cat > $TMP <<'EOF'
for i in range of 10000:
    x is i
EOF
if [ "$LSAN_AVAILABLE" -eq 1 ]; then
    OUT=$(ASAN_OPTIONS="detect_leaks=1:print_summary=1" $ASAN_BIN $TMP 2>&1 || true)
    LEAKED=$(lsan_count_leak_blocks "$OUT" "$RANGE_FRAMES")
    if [ "$LEAKED" -eq 0 ]; then
        ok "range of 10000 — no range allocation leaks"
    else
        fail "range of 10000 leaked" "$LEAKED leak frame(s)"
        echo "$OUT" | grep -E "leak|$RANGE_FRAMES" | head -10
    fi
else
    echo "  SKIP: LeakSanitizer unavailable — leak assertions skipped; ASan checks continue"
fi

cat > $TMP <<'EOF'
for i in range of 5000:
    s is make_str of "x"
EOF
if [ "$LSAN_AVAILABLE" -eq 1 ]; then
    OUT=$(ASAN_OPTIONS="detect_leaks=1:print_summary=1" $ASAN_BIN $TMP 2>&1 || true)
    LEAKED=$(lsan_count_leak_blocks "$OUT" 'make_str')
    if [ "$LEAKED" -eq 0 ]; then
        ok "make_str x 5000 — no make_str leaks"
    else
        fail "make_str leaked" "$LEAKED leak frame(s)"
        echo "$OUT" | grep -E "leak|make_str" | head -10
    fi
fi

cat > $TMP <<'EOF'
d is {a: 1, b: 2, c: 3}
for i in range of 5000:
    k is keys of d
EOF
if [ "$LSAN_AVAILABLE" -eq 1 ]; then
    OUT=$(ASAN_OPTIONS="detect_leaks=1:print_summary=1" $ASAN_BIN $TMP 2>&1 || true)
    LEAKED=$(lsan_count_leak_blocks "$OUT" 'make_list|builtin_keys')
    if [ "$LEAKED" -eq 0 ]; then
        ok "keys x 5000 — no fresh-list leaks"
    else
        fail "keys leaked" "$LEAKED leak frame(s)"
        echo "$OUT" | grep -E "leak|make_list|builtin_keys" | head -10
    fi
fi

# Borrow case must still work: append returns arg->items[0], which is then
# decref'd along with arg. A regression here would be a use-after-free,
# not a leak — ASan catches both.
cat > $TMP <<'EOF'
lst is [1, 2, 3]
for i in range of 5000:
    r is append of [lst, i]
EOF
OUT=$(ASAN_OPTIONS="detect_leaks=$LSAN_AVAILABLE:print_summary=1" $ASAN_BIN $TMP 2>&1 || true)
UAF=$(echo "$OUT" | grep -cE "use-after-free|heap-use-after-free" || true)
if [ "$UAF" -eq 0 ]; then
    ok "append (borrowed return) — no UAF"
else
    fail "append UAF" "$UAF report(s)"
    echo "$OUT" | grep -E "use-after-free" | head -5
fi

# Container-store coverage for #1725. Heap strings make a missed decref visible;
# every mutation family named by the issue executes in this sanitizer process.
cat > $TMP <<'EOF_EIGS'
i is 0
loop while i < 2000:
    a is ["store-" + (str of i), "store-" + (str of i), "store-" + (str of i)]
    a[0] is "store-" + (str of i)
    set_at of [a, 1, "store-" + (str of i)]
    copy_into of [a, 2, ["store-" + (str of i)]]
    list_insert_at of [a, 1, "store-" + (str of i)]
    list_remove_at of [a, 1]
    d is {"field": "store-" + (str of i), "key": "store-" + (str of i), "gone": "store-" + (str of i)}
    d.field is "store-" + (str of i)
    dict_set of [d, "key", "store-" + (str of i)]
    dict_remove of [d, "gone"]
    i is i + 1
EOF_EIGS
OUT=$(ASAN_OPTIONS="detect_leaks=$LSAN_AVAILABLE:print_summary=1" $ASAN_BIN $TMP 2>&1); RC=$?
if [ "$RC" -eq 0 ] && ! printf '%s\n' "$OUT" | grep -qE 'AddressSanitizer|LeakSanitizer|runtime error:'; then
    ok "container stores — index/set_at/copy_into/dot/dict/insert/remove sanitizer-clean"
else
    fail "container stores reported a sanitizer violation" "rc=$RC"
    printf '%s\n' "$OUT" | grep -E 'AddressSanitizer|LeakSanitizer|runtime error:|SUMMARY:' | head -10
fi

rm -f $TMP $ASAN_BIN $ASAN_LOG

echo "Leak Guard: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
