#!/usr/bin/env bash
# Calibration for core_ext_boundary_check.sh: prove the compile leg is parallel
# and that a forbidden private-header edge still makes the gate fail.
set -u
cd "$(dirname "$0")/.." || exit 2
[ "${1:-}" = "--selftest" ] || { echo "usage: tools/core_ext_boundary_selftest.sh --selftest" >&2; exit 2; }
ROOT=$PWD
T=$(mktemp -d "$(dirname "$ROOT")/eigs-core-boundary.XXXXXX") || exit 2
trap 'rm -rf "$T"' EXIT

git archive HEAD | tar -x -C "$T" || { echo "core-ext selftest: archive failed"; exit 2; }
cp tools/core_ext_boundary_check.sh "$T/tools/core_ext_boundary_check.sh" || exit 2

cat > "$T/cc-witness" <<'EOF'
#!/usr/bin/env bash
# Each append is one short write. Their order records the complete compiler
# call intervals, even when the two wrappers start far apart.
events=${CORE_EXT_WITNESS:?}
echo start >> "$events" || exit 2
gcc "$@"
status=$?
echo end >> "$events" || exit 2
exit "$status"
EOF
chmod +x "$T/cc-witness"

run_gate() {
    (cd "$T" && CORE_EXT_JOBS="${SELFTEST_CORE_EXT_JOBS:-2}" CORE_EXT_WITNESS="$T/$1.events" CC="$T/cc-witness" \
        bash tools/core_ext_boundary_check.sh) > "$T/$1.log" 2>&1
}

run_gate green || { cat "$T/green.log"; echo "core-ext selftest: clean gate did not pass"; exit 1; }
# The core-TU population is DECLARED by Makefile SOURCES, so derive the exact
# count from that declaration (the same derivation as the checker's leg A)
# instead of pinning a number: a pinned 28 went stale when #2033 added
# src/jit_checked.c. The floor still catches a derivation that collapses.
n_tus=$(cd "$T" && make --no-print-directory print-SOURCES 2>/dev/null | tr ' ' '\n' | sed -n 's#^src/##p' | grep '\.c$' | sort -u | wc -l)
[ "$n_tus" -ge 28 ] || { echo "core-ext selftest: SOURCES declares only $n_tus core TUs (floor 28)"; exit 1; }
grep -q "leg A: $n_tus core TUs scanned" "$T/green.log" &&
grep -q "leg B: $n_tus core TUs compile" "$T/green.log" &&
grep -q 'OK: no core -> extension-private include edge' "$T/green.log" || {
    cat "$T/green.log"; echo "core-ext selftest: clean populations/verdict changed"; exit 1;
}
awk '/^start$/ { if (++active > 1) overlap = 1 }
     /^end$/   { --active }
     END       { exit !overlap }' "$T/green.events" || {
    cat "$T/green.log"; echo "core-ext selftest: RED: compiler invocations never overlapped"; exit 1;
}

cp "$T/src/alloc.c" "$T/alloc.c.saved"
printf '\n#include "ext_http_internal.h"\n' >> "$T/src/alloc.c"
if run_gate planted; then
    cat "$T/planted.log"; echo "core-ext selftest: planted private-header edge passed"; exit 1
fi
grep -q 'FAIL\[A\]: core TU src/alloc.c includes extension private header "ext_http_internal.h"' "$T/planted.log" || {
    cat "$T/planted.log"; echo "core-ext selftest: planted failure was not attributed"; exit 1;
}
cp "$T/alloc.c.saved" "$T/src/alloc.c"
run_gate restored || { cat "$T/restored.log"; echo "core-ext selftest: restored gate did not pass"; exit 1; }

echo "PASS: core-ext boundary: $n_tus TUs and poisoned-header verdict preserved; parallel overlap observed; planted edge rejected; restore green"
