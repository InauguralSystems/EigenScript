#!/usr/bin/env bash
# EIGS_MAX_HEAP recovery: a caught cap error stays caught, and what the
# handler releases is returned before the next charge (#3070, #3071).
set -u
cd "$(dirname "$0")/.."
bin=${1:-src/eigenscript}
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
fail=0

# #3070: a handler releases a retained value and then grows. Dropping
# under the limit must not withdraw the recovery room, or the handler's
# growth raises a second error outside the try. Where the crossing lands
# relative to the next dispatch depends on the element size, so sweep 400
# paddings: 400 different crossing points. A linked chain crosses through
# small allocations, so every point is a delivered crossing, and collecting
# its 25,000 nodes at the cap allocates the collector's own tables too.
spare=$(printf '%*s' 16000 '' | tr ' ' z)
note=$(printf '%*s' 100 '' | tr ' ' h)
sweep() {   # sweep SHAPE: chain or list
    local escapes=0 pad s grow
    for ((pad = 1; pad <= 400; pad++)); do
        s=$(printf '%*s' "$pad" '' | tr ' ' x)
        if [ "$1" = chain ]; then grow='node is [node, s + (str of i)]'
        else grow='node is append of [node, s + (str of i)]'; fi
        cat > "$d/pad.eigs" <<EIGS
one is 1
spare is "$spare" + (str of one)
node is []
s is "$s"
i is 0
try:
    loop while i < 100000000:
        $grow
        i is i + 1
catch e:
    spare is null
    note is null
    k is 0
    loop while k < 120:
        note is [note, "$note" + (str of k)]
        k is k + 1
    print of e.kind
EIGS
        out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/pad.eigs" 2>&1)
        rc=$?
        if [ "$rc" -ne 0 ] || [ "$out" != limit ]; then
            escapes=$((escapes + 1))
            [ "$escapes" -le 3 ] && printf 'pad %d: rc=%d\n%s\n' "$pad" "$rc" "$out"
        fi
        # The list shape mostly crosses at a refused large request; 100
        # paddings cover it.
        [ "$1" = list ] && [ "$pad" -ge 100 ] && break
    done
    if [ "$escapes" -ne 0 ]; then
        echo "FAIL: $escapes $1 cap errors escaped their try"
        fail=1
    fi
}
sweep chain
sweep list

# #3071: the handler releases its list, then grows about a third of the cap.
# Each append passes xs to a builtin, so the list sits in the possible-root
# buffer and is returned only by a collection.
cat > "$d/grow.eigs" <<'EIGS'
xs is []
i is 0
try:
    loop while i < 100000000:
        xs is append of [xs, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" + (str of i)]
        i is i + 1
catch e:
    xs is null
    print of e.kind
EIGS
cp "$d/grow.eigs" "$d/regrow.eigs"
cat >> "$d/regrow.eigs" <<'EIGS'
ys is []
j is 0
loop while j < 30000:
    ys is append of [ys, "yyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyyy" + (str of j)]
    j is j + 1
n is len of ys
print of f"reallocated {n}"
EIGS
out=$(EIGS_MAX_HEAP=16777216 "$bin" "$d/regrow.eigs" 2>&1)
rc=$?
if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nreallocated 30000' ]; then
    printf 'FAIL: released list was not returned (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# #3071: a worker spawned after the main thread caught at the cap and
# released its list starts normally. Workers cannot run the collector, so
# the first spawn collects first.
cp "$d/grow.eigs" "$d/spawn.eigs"
cat >> "$d/spawn.eigs" <<'EIGS'
define work(n) as:
    acc is []
    k is 0
    loop while k < n:
        acc is append of [acc, "w" + (str of k)]
        k is k + 1
    return len of acc
h is spawn of [work, 1000]
r is thread_join of h
print of f"worker {r}"
EIGS
out=$(EIGS_MAX_HEAP=16777216 "$bin" "$d/spawn.eigs" 2>&1)
rc=$?
if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nworker 1000' ]; then
    printf 'FAIL: worker spawned after a caught cap error (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

[ "$fail" -eq 0 ] && echo "PASS: heap cap recovery"
exit "$fail"
