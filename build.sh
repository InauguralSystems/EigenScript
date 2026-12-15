#!/bin/bash
# Build EigenScript — the language runtime.
# No link-time external dependencies required for the hosted release.
set -e

case "${1:-}" in
    ""|lsp|server|server-db) [ "$#" -le 1 ] || { echo "usage: ./build.sh [lsp|server|server-db]" >&2; exit 2; } ;;
    *) echo "usage: ./build.sh [lsp|server|server-db]" >&2; exit 2 ;;
esac

cd "$(dirname "$0")/src"
WERROR_FLAGS_FILE=../tools/werror_flags.txt
. ../tools/read_werror_flags.sh || exit 1

VERSION=$(cat ../VERSION)
# Compiler is overridable (e.g. CC=clang ./build.sh) so CI can exercise
# more than one toolchain; defaults to gcc.
CC="${CC:-gcc}"
# Anti-drift: the source list is read from the Makefile's SOURCES (the
# single source of truth), like tools/amalgamate.sh already does. build.sh
# used to carry its own copy and it silently fell behind every time a new
# translation unit landed — the CI legs that build through this script
# (install.sh, bench, the OS matrix) then failed at link while `make` was
# green (step.c was the latest instance of the class).
SOURCES=$(grep '^SOURCES :=' ../Makefile | sed 's/^SOURCES :=//; s|\$(SRC_DIR)/||g')
CLI_ONLY=$(grep '^CLI_ONLY :=' ../Makefile | sed 's/^CLI_ONLY :=//; s|\$(SRC_DIR)/||g')
if [ -z "$SOURCES" ]; then
    echo "build.sh: cannot read SOURCES from ../Makefile" >&2
    exit 1
fi

# llhttp (#2370): the builds with the HTTP extension compile the vendored
# parser, read from the Makefile like SOURCES. Its objects are compiled apart
# with -Wno-unused-parameter (the generated parser has unused callback
# parameters; those files are never edited), so every warning of our own files
# still shows.
LLHTTP_SOURCES=$(grep '^LLHTTP_SOURCES :=' ../Makefile | sed 's/^LLHTTP_SOURCES :=//; s|\$(SRC_DIR)/||g')
if [ -z "$LLHTTP_SOURCES" ]; then
    echo "build.sh: cannot read LLHTTP_SOURCES from ../Makefile" >&2
    exit 1
fi
llhttp_objects() {
    LLHTTP_DIR=$(mktemp -d "${TMPDIR:-/tmp}/eigs_llhttp.XXXXXX")
    trap 'rm -rf "$LLHTTP_DIR"' EXIT
    LLHTTP_OBJECTS=""
    for f in $LLHTTP_SOURCES; do
        o="$LLHTTP_DIR/$(basename "$f" .c).o"
        $CC -Wall -Wextra -Werror=implicit-function-declaration $WERROR_FLAGS -Wno-unused-parameter -O2 -fstack-protector-strong -c "$f" -o "$o"
        LLHTTP_OBJECTS="$LLHTTP_OBJECTS $o"
    done
}

# macOS Intel JIT: enabled via the Mach-O TLV-aware prologue (the JIT
# now calls eigs_jit_load_eigs_current instead of inlining %fs:
# tpoff, which is Linux-ELF-only). The dict-field inline cache stays
# off on Darwin — see eigs_jit_get_layout in vm_jit.c — so LOCAL_DOT_GET
# falls through to the slow-path helper. EIGENSCRIPT_JIT_FORCE_OFF
# stays in jit.c as a kill switch for bisection (`./build.sh
# JIT_FLAGS=-DEIGENSCRIPT_JIT_FORCE_OFF=1`).
JIT_FLAGS=""

# The objdir engine may leave a hard link here. Unlink before compiling so
# build.sh never truncates an existing per-variant artifact.
if [ "$1" != "lsp" ]; then rm -f eigenscript; fi

if [ "$1" = "lsp" ]; then
    # Language server (src/eigenlsp) — the editor-intelligence half of the
    # toolchain. Links eigenlsp.c against the runtime (SOURCES minus the
    # CLI-only units, read from the Makefile's CLI_ONLY so the drop list
    # can't drift either), minimal extensions, gcc-only like the rest of
    # build.sh. The stdlib index header it includes (#590) is generated
    # from lib/ first — same rule as the Makefile lsp target.
    bash ../tools/gen_lsp_stdlib_index.sh
    bash ../tools/gen_lsp_builtin_index.sh   # builtin half, #742 — same rule
    LSP_SOURCES=" $SOURCES "
    for u in $CLI_ONLY; do LSP_SOURCES="${LSP_SOURCES/ $u / }"; done
    LSP_SOURCES="$LSP_SOURCES eigenlsp.c"
    $CC -Wall -Wextra -Werror=implicit-function-declaration $WERROR_FLAGS -O2 -fstack-protector-strong -o eigenlsp $LSP_SOURCES \
        -DEIGENSCRIPT_EXT_HTTP=0 \
        \
        -DEIGENSCRIPT_EXT_DB=0 \
        -DEIGENSCRIPT_VERSION="\"$VERSION\"" \
        $JIT_FLAGS \
        -lm -lpthread
    echo "EigenScript LSP $VERSION built. Binary: $(du -sh eigenlsp | cut -f1)"
elif [ "$1" = "server-db" ]; then
    # Server + PostgreSQL profile.
    llhttp_objects
    $CC -Wall -Wextra -Werror=implicit-function-declaration $WERROR_FLAGS -O2 -fstack-protector-strong -o eigenscript $SOURCES ext_gfx.c ext_http.c ext_net.c ext_db.c $LLHTTP_OBJECTS \
        -I/usr/include/postgresql \
        -DEIGENSCRIPT_EXT_HTTP=1 \
        \
        -DEIGENSCRIPT_EXT_DB=1 \
        -DEIGENSCRIPT_EXT_NET=1 \
        -DEIGENSCRIPT_EXT_GFX=1 \
        -DEIGENSCRIPT_VERSION="\"$VERSION\"" \
        $JIT_FLAGS \
        -lm -lpthread -ldl -lpq
    echo "EigenScript $VERSION (server-db) built. Binary: $(du -sh eigenscript | cut -f1)"
elif [ "$1" = "server" ]; then
    # Network server profile.
    llhttp_objects
    $CC -Wall -Wextra -Werror=implicit-function-declaration $WERROR_FLAGS -O2 -fstack-protector-strong -o eigenscript $SOURCES ext_gfx.c ext_http.c ext_net.c $LLHTTP_OBJECTS \
        -DEIGENSCRIPT_EXT_HTTP=1 \
        \
        -DEIGENSCRIPT_EXT_DB=0 \
        -DEIGENSCRIPT_EXT_NET=1 \
        -DEIGENSCRIPT_EXT_GFX=1 \
        -DEIGENSCRIPT_VERSION="\"$VERSION\"" \
        $JIT_FLAGS \
        -lm -lpthread -ldl
    echo "EigenScript $VERSION (server) built. Binary: $(du -sh eigenscript | cut -f1)"
else
    # Hosted release: gfx is compiled in; SDL remains lazy-loaded via dlopen.
    $CC -Wall -Wextra -Werror=implicit-function-declaration $WERROR_FLAGS -O2 -fstack-protector-strong -o eigenscript $SOURCES ext_gfx.c \
        -DEIGENSCRIPT_EXT_HTTP=0 \
        \
        -DEIGENSCRIPT_EXT_DB=0 \
        -DEIGENSCRIPT_EXT_GFX=1 \
        -DEIGENSCRIPT_VERSION="\"$VERSION\"" \
        $JIT_FLAGS \
        -lm -lpthread -ldl
    echo "EigenScript $VERSION built. Binary: $(du -sh eigenscript | cut -f1)"
fi
