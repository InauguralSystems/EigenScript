#!/usr/bin/env bash
# Capture only into new directories. A previous frame cannot satisfy a run.
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
cd "$root"
. tests/gfx_headless.sh
EIGS_TMO=${EIGS_TMO:-timeout}
out=${1:-ui-frames}
mode=${2:-}
mkdir -p "$out"
out=$(cd "$out" && pwd)
capture() {
    local program=$1 name said rc=0
    name=$(basename "$program" .eigs)
    mkdir "$out/$name"
    said=$(gfx_headless_run 45 env SDL_AUDIODRIVER=dummy EIGS_GFX_READY=one-frame \
        EIGS_GFX_DUMP="$out/$name" "$root/src/eigenscript" "$program" </dev/null) || rc=$?
    [ -n "$said" ] && printf '%s\n' "$said"
    if [ "$rc" -ne 0 ]; then return "$rc"; fi
    # --control-only on a host with no renderer (the control fixture says so)
    # is a capability skip, and exits 0: the suite's child ledger counts every
    # nonzero exit as a run it cannot trust. A lane that owns renderer
    # coverage still fails, and so does the full sweep.
    if [ ! -s "$out/$name/frame.ppm" ] && [ "$mode" = --control-only ] &&
       ! gfx_renderer_required && grep -qxF 'SKIP: renderer unavailable' <<< "$said"; then
        exit 0
    fi
    test -s "$out/$name/frame.ppm" || { echo "Missing frame for $program" >&2; return 1; }
    echo "Captured $name"
}
capture tests/fixtures/ui_screenshots/control.eigs
printf 'P6\n3 2\n255\n\021\042\063\104\125\146\104\125\146\167\210\231\021\042\063\021\042\063' |
    cmp - "$out/control/frame.ppm"
if [ "$mode" = --control-only ]; then exit 0; fi
# Match the example suite: network servers and error fixtures are excluded.
git grep -lz 'gfx_' -- 'examples/*.eigs' ':!examples/**/errors/**' |
while IFS= read -r -d '' program; do
    if grep -q net_listen "$program"; then continue; fi
    capture "$program"
done
