#!/usr/bin/env bash
# Lists, dictionaries and functions that hold each other 100,000 levels deep are
# released without that much C stack. Each program runs in 1 MiB of it. It makes
# a collection happen before the release: until then the collector's own list of
# candidates holds every level, and they go one by one. A collection after it
# releases what was a candidate again.
set -u
unset EIGS_OBS_FORCE EIGS_TRACE EIGS_REPLAY EIGS_REPLAY_STRICT
cd "$(dirname "$0")/.."
bin=${1:-src/eigenscript}
case $bin in /*) ;; *) bin=$PWD/$bin ;; esac
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
fail=0
. tests/lsan_classify.sh || { echo "FAIL: cannot load tests/lsan_classify.sh"; exit 1; }
declare -F lsan_classify >/dev/null || { echo "FAIL: lsan_classify undefined"; exit 1; }

cat > "$d/head.eigs" <<'EOF'
define collect() as:
    for i in range of 12000:
        local d is {}
        d.self is d
    return 0
define wrap(f) as:
    return () => f
define lists() as:
    local a is []
    for i in range of 100000:
        a is [a, i]
    return a
define dicts() as:
    local a is {}
    for i in range of 100000:
        a is {"next": a}
    return a
define functions() as:
    local a is 0
    for i in range of 100000:
        a is wrap of a
    return a
EOF

# check LABEL LIMIT WANT: run head.eigs and the program on stdin within LIMIT
# bytes of heap (0: no limit). It must exit 0 with WANT on stdout, report
# nothing, and have released everything.
check() {
    local out rc
    cat "$d/head.eigs" - > "$d/program.eigs"
    out=$(ulimit -s 1024 && EIGS_ALLOC_STATS=1 EIGS_MAX_HEAP=$2 "$bin" "$d/program.eigs" 2>"$d/err")
    rc=$?
    lsan_classify "$out
$(cat "$d/err")"
    if [ $? -eq 2 ] && [ "$rc" -eq 0 ] && [ "$out" = "$3" ] &&
       grep -Eq '^eigs-alloc-stats: .* live=0( |$)' "$d/err"; then
        echo "  PASS: $1"
    else
        echo "  FAIL: $1 (rc=$rc)"
        printf '%s\n' "$out" | head -5
        head -20 "$d/err"
        fail=1
    fi
}

check "a list" 0 "2 released" <<'EOF'
x is lists of null
collect of null
n is len of x
x is 0
collect of null
print of f"{n} released"
EOF
check "a dictionary" 0 "1 released" <<'EOF'
x is dicts of null
collect of null
n is len of (keys of x)
x is 0
collect of null
print of f"{n} released"
EOF
check "a chain of functions" 0 "fn released" <<'EOF'
x is functions of null
collect of null
n is type of x
x is 0
collect of null
print of f"{n} released"
EOF
# At each level below the first ones, all three containers wait at once. A weak
# reference to one of them finds nothing later, also not the list that now has
# its place.
check "a list of three at each level" 0 "3 released, 100 gone" <<'EOF'
seen is []
define siblings() as:
    local a is []
    for i in range of 100:
        local d is {"j": i}
        append of [seen, weak_ref of d]
        a is [a, {"k": i}, d]
    return a
x is siblings of null
collect of null
n is len of x
x is 0
later is []
for i in range of 200:
    append of [later, [i]]
    append of [seen, weak_ref of later[i]]
gone is 0
for w in seen:
    if (weak_get of w) == null:
        gone is gone + 1
print of f"{n} released, {gone} gone"
EOF
check "a local of a function that returns" 0 "2 released" <<'EOF'
define f() as:
    local x is lists of null
    collect of null
    return len of x
n is f of null
collect of null
print of f"{n} released"
EOF
check "a local of a function that raises" 0 "stop released" <<'EOF'
define f() as:
    local x is lists of null
    collect of null
    throw of "stop"
n is ""
try:
    f of null
catch e:
    n is e
collect of null
print of f"{n} released"
EOF
check "a mix of all three, as deep as a heap limit allows" 16777216 "limit released" <<'EOF'
a is 0
n is ""
try:
    loop while true:
        a is wrap of ([{"f": a}])
catch e:
    n is e.kind
a is 0
print of f"{n} released"
EOF
check "a list in a sandbox, as deep as a heap limit allows" 16777216 "true released" <<'EOF'
r is sandbox_run of "a is []\ntry:\n    loop while true:\n        a is [a, 1]\ncatch e:\n    a is 0\ntry:\n    b is buffer of 1000\ncatch e:\n    b is 0\n1\n"
print of f"{r.ok} released"
EOF

if [ "$fail" -eq 0 ]; then echo "PASS: deep release"; else echo "FAIL: deep release"; exit 1; fi
