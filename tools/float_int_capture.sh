#!/bin/sh
# Source in a single build step. For the compiler symlinks only, record the
# invocation in its own file (also safe for parallel builds), then restore
# PATH so CI's compiler guard sees the original argv and cannot recurse.
case ${0##*/} in
    clang|cc|gcc|musl-gcc|emcc|python3)
        set -eu
        tool=${0##*/}
        PATH=$FLOAT_INT_PATH
        if [ "$tool" != python3 ] || [ "${1-} ${2-} ${3-}" = "-m ziglang cc" ]; then
            log=$(mktemp "$FLOAT_INT_TRACE/argv.XXXXXXXX")
            printf '%s\0' "$PWD" "$tool" "$#" "$@" > "$log"
        fi
        exec "$tool" "$@"
        ;;
esac

FLOAT_INT_TRACE=$(mktemp -d)
trap 'rm -rf "$FLOAT_INT_TRACE"' EXIT
FLOAT_INT_PATH=$PATH
export FLOAT_INT_TRACE FLOAT_INT_PATH
for compiler in clang cc gcc musl-gcc emcc python3; do
    if command -v "$compiler" >/dev/null; then
        ln -s "$PWD/tools/float_int_capture.sh" "$FLOAT_INT_TRACE/$compiler"
    fi
done
PATH=$FLOAT_INT_TRACE:$PATH
