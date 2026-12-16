#!/usr/bin/env bash
# Wall times include the first read. Keep this separate from the fixed
# instruction-count workloads and the deterministic-output corpus.
set -eu
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
for enabled in false true; do
    echo "100,000 additional live closures = $enabled (milliseconds per 10,000 reads)"
    echo "with_closures is $enabled" > "$dir/reads.eigs"
    cat >> "$dir/reads.eigs" <<'EIGS'
define mk(a) as:
    return () => a
clos is []
heap is []
i is 0
loop while i < 100000:
    if with_closures:
        append of [clos, mk of i]
    append of [heap, {"k": i}]
    i is i + 1

define plain(t, n) as:
    local j is 0
    local s is 0
    loop while j < n:
        s is s + t.k
        j is j + 1
    return s

define reader(h, n) as:
    local j is 0
    local s is 0
    loop while j < n:
        s is s + (weak_get of h).k
        j is j + 1
    return s

define caller(n) as:
    local tl is {"k": 3}
    local wl is weak_ref of tl
    return reader of [wl, n]

bound is {"k": 3}
wb is weak_ref of bound
holder is [null, {"k": 3}]
wc is weak_ref of holder[1]
nested is [[{"k": 3}]]
wn is weak_ref of nested[0][0]
obj is {"a": {"b": {"k": 3}}}
wf is weak_ref of obj.a.b
keep is mk of {"k": 3}
wh is weak_ref of (keep of null)

t0 is monotonic_ms of null
x is plain of [bound, 10000]
t1 is monotonic_ms of null
y is reader of [wb, 10000]
t2 is monotonic_ms of null
z is reader of [wc, 10000]
t3 is monotonic_ms of null
q is caller of 10000
t4 is monotonic_ms of null
r is reader of [wn, 10000]
t5 is monotonic_ms of null
u is reader of [wf, 10000]
t6 is monotonic_ms of null
v is reader of [wh, 10000]
t7 is monotonic_ms of null
assert of (x == 30000 and y == x and z == x and q == x and r == x and u == x and v == x)
print of ["plain", t1 - t0, "bound", t2 - t1, "container", t3 - t2, "caller", t4 - t3, "nested", t5 - t4, "field", t6 - t5, "closure", t7 - t6]
EIGS
    build/release/eigenscript "$dir/reads.eigs"
done
