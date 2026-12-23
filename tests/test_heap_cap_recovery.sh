#!/usr/bin/env bash
# EIGS_MAX_HEAP recovery: a caught cap error stays caught, and what the
# handler releases is returned before the next charge (#3070, #3071).
set -u
cd "$(dirname "$0")/.."
bin=${1:-src/eigenscript}
case $bin in /*) ;; *) bin=$PWD/$bin ;; esac   # the import row runs from $d
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
fail=0
# Every capture below merges stderr. A hard sanitizer report fails the
# row at any exit code, even when the expected markers are also present.
# The script has changed to the repository root above, whatever its
# own path was. A missing classifier must not read as "no report".
. tests/lsan_classify.sh || { echo "FAIL: cannot load tests/lsan_classify.sh"; exit 1; }
declare -F lsan_classify >/dev/null || { echo "FAIL: lsan_classify undefined"; exit 1; }
sanitizer_check() {   # sanitizer_check OUTPUT LABEL
    lsan_classify "$1"
    if [ $? -eq 1 ]; then
        printf 'FAIL: sanitizer diagnostic in %s\n%s\n' "$2" "$1"
        fail=1
    fi
}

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
        sanitizer_check "$out" "pad sweep"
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
sanitizer_check "$out" "released list"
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
sanitizer_check "$out" "spawn after cap"
if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nworker 1000' ]; then
    printf 'FAIL: worker spawned after a caught cap error (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# A retained chain keeps the live graph close to the limit. Check the
# actual high-water mark, including collector tables, and require every
# round to finish. Leave space for the larger source in the variants.
rounds=${HEAP_ROUNDS:-200}
block=$(printf '%*s' 8192 '' | tr ' ' k)
# The chains are sized for the default build, whose empty program peaks
# at 165,240 tracked bytes. Builds with more startup state (the server
# extensions add about 34 KB) shorten them by that much, at about 150
# bytes a node, so the setup outside the try still fits under the cap.
echo 'x is 1' > "$d/empty.eigs"
out=$(EIGS_ALLOC_STATS=1 "$bin" "$d/empty.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "startup footprint probe"
base0=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
if [ "$rc" -ne 0 ] || [ -z "$base0" ]; then
    printf 'FAIL: startup footprint probe (rc=%d)\n%s\n' "$rc" "$out"
    exit 1
fi
startup=0
[ "$base0" -gt 165240 ] && startup=$(( (base0 - 165240 + 149) / 150 ))
for shape in retry keep nested handler; do
    nodes=25000
    [ "$shape" = retry ] && nodes=25542
    [ "$shape" = keep ] && nodes=24000
    nodes=$((nodes - startup))
    {
        cat <<EIGS
base is []
i is 0
loop while i < $nodes:
    base is [base, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"]
    i is i + 1
EIGS
        [ "$shape" = keep ] && echo 'keep is []'
        cat <<EIGS
r is 0
loop while r < $rounds:
    try:
EIGS
        indent=''
        case "$shape" in
            keep|nested|handler) echo '        try:'; indent='    ' ;;
        esac
        cat <<EIGS
${indent}        tmp is []
${indent}        loop while 1 < 2:
${indent}            tmp is [tmp, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" + (str of r)]
EIGS
        if [ -n "$indent" ]; then
            echo '        catch inner:'
            echo '            tmp is null'
            if [ "$shape" = keep ]; then
                # Retain across catches until the enclosing try has to
                # reclaim the chain. Rebasing on live lets it grow forever.
                echo "            keep is [keep, \"$block\" + (str of r)]"
            elif [ "$shape" = handler ]; then
                echo '            loop while 1 < 2:'
                echo '                tmp is [tmp, "again" + (str of r)]'
            else
                echo '            r is r + 1'
            fi
        fi
        if [ "$shape" = keep ]; then
            echo '    catch e:'
            echo '        keep is []'
            echo '    r is r + 1'
            echo 'print of r'
        else
            cat <<'EIGS'
    catch e:
        tmp is null
        r is r + 1
print of r
EIGS
        fi
    } > "$d/retry.eigs"
    out=$(EIGS_MAX_HEAP=4194304 EIGS_ALLOC_STATS=1 "$bin" "$d/retry.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "catch loop"
    peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
    # Tighter than the hard stop: this graph needs under 1.5 MiB
    # for recovery and collector workspace together.
    if [ "$rc" -ne 0 ] || ! grep -Fxq "$rounds" <<< "$out" ||
       [ -z "$peak" ] || [ "$peak" -gt $((4194304 + 1572864)) ]; then
        printf 'FAIL: %s catch loop (rc=%d)\n%s\n' "$shape" "$rc" "$out"
        fail=1
    fi
done

# Serialize claims, keeping all eight workers alive until the last
# claim. They cannot each take a MiB from the same four MiB budget.
cat > "$d/share.eigs" <<'EIGS'
ready is channel of 8
go is channel of 8
define share(n) as:
    held is null
    try:
        held is buffer of 131072
    catch err:
        held is buffer of 1024
    send of [ready, len of held]
    recv of go
    return len of held
handles is []
loop while (len of handles) < 8:
    append of [handles, spawn of [share, 0]]
    recv of ready
small is 0
large is 0
for handle in handles:
    send of [go, 1]
for handle in handles:
    size is thread_join of handle
    if size == 1024:
        small is small + 1
    if size == 131072:
        large is large + 1
print of f"{small} {large}"
EIGS
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/share.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "shared worker cap"
if [ "$rc" -ne 0 ] || ! grep -Exq '5 3|6 2|7 1' <<< "$out"; then
    printf 'FAIL: shared worker cap (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# A front end allocates without dispatch. Under the cap it stops before
# the out-of-memory bound and the loader raises a catchable cap error;
# the handler can then load a small module. Uncaught, it is a diagnostic
# with status 1, never the out-of-memory exit (71).
awk 'BEGIN{for(j=0;j<12000;j++) printf "define big_%d(a) as:\n    return a + %d\n", j, j}' > "$d/big.eigs"
printf 'define small(a) as:\n    return a + 1\n' > "$d/small.eigs"
# Nested statements: the same definitions inside one block.
awk 'BEGIN{print "if true:"; for(j=0;j<2000;j++) printf "    define blk_%d(a) as:\n        return a + %d\n", j, j}' > "$d/block.eigs"
# One statement: a 60,000-element list literal grows the parse tree
# without crossing a statement boundary.
awk 'BEGIN{printf "x is ["; for(j=0;j<60000;j++) printf "%d, ", j; print "0]"}' > "$d/one.eigs"
for how in load_file eval import statement block; do
    case $how in
        load_file) call="load_file of \"$d/big.eigs\"" ;;
        eval) call="eval of (read_text of \"$d/big.eigs\")" ;;
        import) call="import big" ;;
        statement) call="load_file of \"$d/one.eigs\"" ;;
        block) call="load_file of \"$d/block.eigs\"" ;;
    esac
    cat > "$d/front.eigs" <<EIGS
try:
    $call
    print of "loaded"
catch e:
    print of e.kind
load_file of "$d/small.eigs"
print of (small of 41)
EIGS
    out=$(cd "$d" && EIGS_MAX_HEAP=4194304 EIGS_ALLOC_STATS=1 "$bin" "$d/front.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "$how refusal"
    peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
    if [ "$rc" -ne 0 ] || ! grep -Fxq limit <<< "$out" || ! grep -Fxq 42 <<< "$out" ||
       [ -z "$peak" ] || [ "$peak" -gt $((4194304 + 8388608)) ]; then
        printf 'FAIL: %s refusal at the cap (rc=%d)\n%s\n' "$how" "$rc" "$out"
        fail=1
    fi
done
printf 'load_file of "%s/big.eigs"\n' "$d" > "$d/front.eigs"
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/front.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "uncaught load refusal"
if [ "$rc" -ne 1 ] || ! grep -q 'heap cap exceeded' <<< "$out"; then
    printf 'FAIL: uncaught load refusal (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/big.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "main script refusal"
if [ "$rc" -ne 1 ] || ! grep -q 'heap cap exceeded' <<< "$out" || grep -q 'Parse error' <<< "$out"; then
    printf 'FAIL: main script compile at the cap (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi
out=$(EIGS_MAX_HEAP=4194304 "$bin" --json "$d/big.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "main script JSON refusal"
if [ "$rc" -ne 1 ] || [ "$(grep -c . <<< "$out")" -ne 1 ] ||
   ! grep -q '^{"version":1,"code":"limit","kind":"runtime","message":"heap cap exceeded"' <<< "$out"; then
    printf 'FAIL: main script JSON refusal (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi
awk 'BEGIN{for(j=0;j<2000;j++) printf "define cmp_%d(a) as:\n    return a + %d\n", j, j}' > "$d/compile.eigs"
out=$(EIGS_MAX_HEAP=4194304 "$bin" --json "$d/compile.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "compile-stage JSON refusal"
if [ "$rc" -ne 1 ] || [ "$(grep -c . <<< "$out")" -ne 1 ] ||
   ! grep -q '^{"version":1,"code":"limit"' <<< "$out"; then
    printf 'FAIL: compile-stage JSON refusal is not one object (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi
# sandbox_run source: the cap, not the sandbox's compile allowance.
printf 'r is sandbox_run of [read_text of "%s/big.eigs", 1000, 1073741824, 10000000]\nprint of r.error.kind\n' "$d" > "$d/front.eigs"
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/front.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "sandbox source refusal"
if [ "$rc" -ne 0 ] || [ "$out" != limit ]; then
    printf 'FAIL: sandbox source refusal (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# try_parse cannot call a stopped parse invalid syntax: it raises.
printf 'try:\n    print of (try_parse of (read_text of "%s/big.eigs"))\ncatch e:\n    print of e.kind\n' "$d" > "$d/front.eigs"
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/front.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "try_parse refusal"
if [ "$rc" -ne 0 ] || [ "$out" != limit ]; then
    printf 'FAIL: try_parse refusal (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi
# The REPL only sees a front-end error: the stop says why on stderr,
# and the next input still runs.
awk 'BEGIN{print "if true:"; for(j=0;j<100;j++){printf "    a%d is [", j; for(k=0;k<500;k++) printf "0, "; print "0]"} print ""; print "print of \"after\""}' > "$d/repl.txt"
out=$(EIGS_MAX_HEAP=4194304 "$bin" < "$d/repl.txt" 2>&1)
rc=$?
sanitizer_check "$out" "REPL refusal"
if [ "$rc" -ne 0 ] || ! grep -q 'heap cap exceeded while compiling' <<< "$out" || ! grep -q after <<< "$out"; then
    printf 'FAIL: REPL refusal (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi
# The parser's group table covers a whole parenthesized span in one
# request; it is checked before it is made (here 12.8 MB at a 56 MiB cap).
python3 -c "
inner = ', '.join('[' + ', '.join(['0'] * 80000) + ']' for _ in range(5))
print('x is ' + '(' * 9 + '[' + inner + ']' + ')' * 9)" > "$d/group.eigs"
printf 'try:\n    load_file of "%s/group.eigs"\n    print of "loaded"\ncatch e:\n    print of e.kind\n' "$d" > "$d/front.eigs"
out=$(EIGS_MAX_HEAP=58720256 "$bin" "$d/front.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "group table refusal"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 <<< "$out")" != limit ]; then
    printf 'FAIL: group table refusal (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# One expression whose bytecode outgrows the hard bound by itself (a
# 4 MiB code-array resize at a 32 MiB cap): compilation finishes the
# statement past the bound, then stops and raises instead of exiting.
awk 'BEGIN{printf "define f() as:\n    return {"; for(j=0;j<60000;j++) printf "\"k%d\": %d, ", j, j; print "\"end\": 0}"}' > "$d/dictf.eigs"
printf 'try:\n    load_file of "%s/dictf.eigs"\n    print of "loaded"\ncatch e:\n    print of e.kind\n' "$d" > "$d/front.eigs"
out=$(EIGS_MAX_HEAP=33554432 "$bin" "$d/front.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "bytecode growth refusal"
if [ "$rc" -ne 0 ] || [ "$(tail -n 1 <<< "$out")" != limit ]; then
    printf 'FAIL: bytecode growth refusal (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# Fail closed: a unit the stop cut short never runs, not even the
# statements compiled before the cap. The first and last statements
# have visible effects; neither may appear, at the CLI or via import.
{
    echo 'print of "PREFIX-RAN"'
    awk 'BEGIN{for(j=0;j<2000;j++) printf "define cut_%d(a) as:\n    return a + %d\n", j, j}'
    echo 'print of "TAIL-RAN"'
} > "$d/cut.eigs"
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/cut.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "cut unit at the CLI"
if [ "$rc" -ne 1 ] || grep -q 'RAN' <<< "$out" || ! grep -q 'heap cap exceeded' <<< "$out"; then
    printf 'FAIL: a cut unit ran at the CLI (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi
printf 'try:\n    import cut\ncatch e:\n    print of e.kind\n' > "$d/front.eigs"
out=$(cd "$d" && EIGS_MAX_HEAP=4194304 "$bin" "$d/front.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "cut unit through import"
if [ "$rc" -ne 0 ] || grep -q 'RAN' <<< "$out" || [ "$(tail -n 1 <<< "$out")" != limit ]; then
    printf 'FAIL: a cut unit ran through import (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# A refusal between full scans retires sole pins. A parent buffered
# before its child exposes the child only after the parent goes, so the
# retirement repeats until a pass frees nothing.
cat > "$d/pins.eigs" <<'EIGS'
try:
    big is buffer of 900000
catch e:
    print of e.kind
c is [buffer of 200000]
p is [c]
q is p
q is null
c is null
p is null
b is buffer of 400000
print of (len of b)
EIGS
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/pins.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "exposed child pin"
if [ "$rc" -ne 0 ] || [ "$out" != $'limit\n400000' ]; then
    printf 'FAIL: exposed child pin (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# #3145: a join of 1,000 references to one 100 KB string renders 100 MB.
# Its per-element copies ran before its charge and passed the hard bound,
# and the process exited with status 71 inside the try. It is a caught
# `limit` now, and so is a send or spawn of the same aliased list.
head -c 100000 /dev/zero | tr '\0' a > "$d/b100k.txt"
for op in 'join of [xs, ","]' 'send of [channel of 1, xs]' \
          'thread_join of (spawn of [count, xs])'; do
    cat > "$d/alias.eigs" <<EIGS
define count(v) as:
    return len of v
b is read_text of "$d/b100k.txt"
xs is []
k is 0
loop while k < 1000:
    append of [xs, b]
    k is k + 1
try:
    s is $op
    print of "ok"
catch e:
    print of e.kind
print of "after"
EIGS
    out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/alias.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "aliased copy: $op"
    if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nafter' ]; then
        printf 'FAIL: aliased copy %s (rc=%d)\n%s\n' "$op" "$rc" "$out"
        fail=1
    fi
done

# #3145: the hard bound (limit + 8 MiB) holds for the collector's own
# tables too. A refusal at a 64 MiB cap scans a 300,000-node chain, and
# the scan's tables would pass the bound: the collection is declined and
# the error is still caught. Before #3145 the allocator exited with status
# 71 inside the try. (Teardown, which may collect past the bound, is in the
# peak, so a separate retry loop checks the process bound below.)
cat > "$d/gctab.eigs" <<'EIGS'
define f(x) as:
    return x
base is []
i is 0
loop while i < 300000:
    base is [base, "b"]
    i is i + 1
try:
    tmp is []
    loop while 1 < 2:
        tmp is [tmp, "x"]
catch e:
    tmp is null
    print of e.kind
print of "after"
EIGS
out=$(EIGS_MAX_HEAP=67108864 EIGS_ALLOC_STATS=1 "$bin" "$d/gctab.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "collector tables at the hard bound"
peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
if [ "$rc" -ne 0 ] || [ "$(grep -v '^eigs-alloc-stats' <<< "$out")" != $'limit\nafter' ]; then
    printf 'FAIL: collector tables at the hard bound (rc=%d peak=%s)\n%s\n' "$rc" "$peak" "$out"
    fail=1
fi

# #3145 (review): a collection that declines its tables keeps its cycle
# candidates. A self-referential list dropped before the refusal is still
# reclaimed later, so the run ends with nothing tracked live.
sed 's/^try:$/c is [1]\nappend of [c, c]\nc is null\ntry:/' "$d/gctab.eigs" > "$d/gccand.eigs"
out=$(EIGS_MAX_HEAP=67108864 EIGS_ALLOC_STATS=1 "$bin" "$d/gccand.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "cycle candidates kept across a declined collection"
if [ "$rc" -ne 0 ] || ! grep -q '^eigs-alloc-stats: .* live=0 .* tracked=0$' <<< "$out" ||
   [ "$(grep -v '^eigs-alloc-stats' <<< "$out")" != $'limit\nafter' ]; then
    printf 'FAIL: cycle candidates kept across a declined collection (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# #3145: the same program, keeping the 300,000-node chain past the catch.
# It ends above the bound, so teardown's own collection must complete
# there instead of exiting with status 71.
sed '/^    tmp is null$/d' "$d/gctab.eigs" > "$d/gckeep.eigs"
out=$(EIGS_MAX_HEAP=67108864 "$bin" "$d/gckeep.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "teardown past the hard bound"
if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nafter' ]; then
    printf 'FAIL: teardown past the hard bound (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# #3182: sandbox_run copies the shared lists of this descriptor out to more
# than 8 MiB past the limit, then refuses it. A collection can start there and
# decline its first table, which used to end the process with status 71. The
# dropped copies need no scan: left in the candidate buffer, they raised the
# handler again.
cat > "$d/gcfirst.eigs" <<'EIGS'
part is [1]
for i in range of 4:
    part is [part, part, part, part, part, part, part, part, part, part]
child is [[0, 0, 0, 40], [part]]
children is []
for i in range of 8:
    append of [children, child]
try:
    r is sandbox_run of [[1, [0, 0, 0, 40], [0], children], 100000, 1000000]
    print of r
catch e:
    print of e.kind
print of "after"
EIGS
for cap in 2097152 2621440 3145728; do
    out=$(EIGS_MAX_HEAP=$cap "$bin" "$d/gcfirst.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "collection past the hard bound, cap $cap"
    if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nafter' ]; then
        printf 'FAIL: collection past the hard bound, cap %d (rc=%d)\n%s\n' "$cap" "$rc" "$out"
        fail=1
    fi
done

# #3182: the same in a plain loop. The collector's tables for the 150,000 lists
# that stay do not fit, and the temporary lists that the loop releases were
# kept with them: it ran at a cap of 42 MB and was refused at these two.
cat > "$d/temporaries.eigs" <<'EIGS'
table is []
for i in range of 150:
    append of [table, [[j] for j in range of 1000]]
total is 0
k is 0
loop while k < 200000:
    pair is [k, [k]]
    first is pair[1]
    total is total + first[0]
    k is k + 1
print of total
EIGS
for cap in 44000000 56000000; do
    out=$(EIGS_MAX_HEAP=$cap "$bin" "$d/temporaries.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "temporary lists beside many that stay, cap $cap"
    if [ "$rc" -ne 0 ] || [ "$out" != 19999900000 ]; then
        printf 'FAIL: temporary lists beside many that stay, cap %d (rc=%d)\n%s\n' "$cap" "$rc" "$out"
        fail=1
    fi
done

# #3145: native ops whose allocations pass the hard bound but stay within
# limit + 16 MiB. Each made its copy without charging it first and exited
# with status 71 inside the try; each finishes now and the try catches
# `limit`.
head -c 20000000 /dev/zero | tr '\0' z > "$d/b20m.txt"
head -c 5000000 "$d/b20m.txt" > "$d/b5m.txt"
head -c 4000000 "$d/b20m.txt" > "$d/b4m.txt"
big5="s is read_text of [\"$d/b5m.txt\", 20000000]"
big4="s is read_text of [\"$d/b4m.txt\", 20000000]"
mk=$'define mk as:\n    b is read_text of "'"$d"$'/b100k.txt"\n    xs is []\n    k is 0\n    loop while k < 1000:\n        append of [xs, b]\n        k is k + 1\n    return xs'
while IFS='|' read -r cap pre op; do
    { printf '%b\n' "$pre"
      printf 'try:\n    r is %s\n    print of "ok"\ncatch e:\n    print of e.kind\nprint of "after"\n' "$op"
    } > "$d/native.eigs"
    out=$(EIGS_MAX_HEAP=$cap "$bin" "$d/native.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "native op past the bound: $op"
    if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nafter' ]; then
        printf 'FAIL: native op past the hard bound: %s (rc=%d)\n%s\n' "$op" "$rc" "$out"
        fail=1
    fi
done <<ROWS
4194304|x is 0|exec_capture of ["head", "-c", "9500000", "$d/b20m.txt"]
6291456|$big5|str of s
5242880|$big4|regex_match of [s, "^(.*)\$"]
ROWS
for op in 'task_join of (task_spawn of mk)' 'thread_join of (spawn of mk)'; do
    { printf '%s\n' "$mk"
      printf 'try:\n    r is %s\n    print of "ok"\ncatch e:\n    print of e.kind\nprint of "after"\n' "$op"
    } > "$d/taskres.eigs"
    out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/taskres.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "result of $op past the bound"
    # The worker's own uncaught error is reported where it ends (one line).
    if [ "$rc" -ne 0 ] || [ "$(sed -E 's/^Error <native>:[0-9]+: heap cap exceeded$/worker error/' <<< "$out")" != $'worker error\nlimit\nafter' ]; then
        printf 'FAIL: result of %s past the hard bound (rc=%d)\n%s\n' "$op" "$rc" "$out"
        fail=1
    fi
done

# #3145: a front end checks each copy of a long token against the stop
# level (limit + 4 MiB) before making it. A 6 MB string literal at a 4 MiB
# limit is refused while compiling, and its token, tree and constant copies
# no longer carry the peak to about three times the literal (SPEC "Heap
# budget": the source text plus the stop level). #3182: the same holds for the
# copy of the source that the bytecode keeps, here of a 6 MB comment.
{ printf 's is "'; head -c 6000000 /dev/zero | tr '\0' a; printf '"\nprint of "ran"\n'; } > "$d/literal.eigs"
{ printf '# '; head -c 6000000 /dev/zero | tr '\0' a; printf '\nprint of "ran"\n'; } > "$d/comment.eigs"
for long in literal comment; do
    out=$(EIGS_MAX_HEAP=4194304 EIGS_ALLOC_STATS=1 "$bin" "$d/$long.eigs" 2>&1)
    rc=$?
    sanitizer_check "$out" "long $long at the stop level"
    peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
    if [ "$rc" -ne 1 ] || ! grep -q 'heap cap exceeded while compiling' <<< "$out" ||
       grep -qx ran <<< "$out" || [ -z "$peak" ] || [ "$peak" -gt $((8388608 + 262144)) ]; then
        printf 'FAIL: long %s at the stop level (rc=%d peak=%s)\n%s\n' "$long" "$rc" "$peak" "$out"
        fail=1
    fi
done

# #3145: the deferred raise is bounded at limit + 16 MiB, however many
# requests cross before it is delivered. (a) A handler that catches a
# large join and retries it 1,000 times, then appends 100 KB strings in a
# loop until the cap refuses again. (b) Both native results alone need
# more than the cap plus 32 MiB. Refuse before copying, then keep running.
cat > "$d/retry.eigs" <<EIGS
b is read_text of "$d/b100k.txt"
xs is []
k is 0
loop while k < 1000:
    append of [xs, b]
    k is k + 1
n is 0
loop while n < 1000:
    try:
        s is join of [xs, ","]
    catch e:
        n is n + 1
acc is []
try:
    loop while 1 < 2:
        append of [acc, b + "x"]
catch e:
    acc is null
    print of e.kind
print of n
EIGS
out=$(EIGS_MAX_HEAP=4194304 EIGS_ALLOC_STATS=1 "$bin" "$d/retry.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "retried join and native appends"
peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
if [ "$rc" -ne 0 ] || [ "$(grep -v '^eigs-alloc-stats' <<< "$out")" != $'limit\n1000' ] ||
   [ -z "$peak" ] || [ "$peak" -gt $((4194304 + 16777216)) ]; then
    printf 'FAIL: retried join stays within limit + 16 MiB (rc=%d peak=%s)\n%s\n' "$rc" "$peak" "$out"
    fail=1
fi
head -c 7000000 "$d/b20m.txt" > "$d/b7m.txt"
cat > "$d/groups.eigs" <<EIGS
s is read_text of ["$d/b7m.txt", 20000000]
try:
    m is regex_match of [s, "^((((((.*))))))\$"]
    print of len of m
catch e:
    print of e.kind
print of "after"
EIGS
out=$(EIGS_MAX_HEAP=12582912 EIGS_ALLOC_STATS=1 "$bin" "$d/groups.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "one op past limit + 16 MiB"
peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
if [ "$rc" -ne 0 ] || [ "$(grep -v '^eigs-alloc-stats' <<< "$out")" != $'limit\nafter' ] ||
   [ -z "$peak" ] || [ "$peak" -gt 12582912 ]; then
    printf 'FAIL: combined captures (rc=%d peak=%s)\n%s\n' "$rc" "$peak" "$out"
    fail=1
fi

cat > "$d/buffer.eigs" <<EIGS
try:
    b is read_bytes_buf of "$d/b7m.txt"
catch e:
    print of e.kind
print of "after"
EIGS
for mode in record replay; do
    if [ "$mode" = record ]; then
        out=$(EIGS_MAX_HEAP=4194304 EIGS_TRACE="$d/buffer.tape" "$bin" "$d/buffer.eigs" 2>&1)
        rc=$?
    else
        out=$(EIGS_MAX_HEAP=4194304 EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/buffer.tape" "$bin" "$d/buffer.eigs" 2>&1)
        rc=$?
    fi
    sanitizer_check "$out" "byte buffer $mode"
    if [ "$rc" -ne 0 ] || [ "$out" != $'limit\nafter' ]; then
        printf 'FAIL: oversized byte buffer %s (rc=%d)\n%s\n' "$mode" "$rc" "$out"
        fail=1
    fi
done

# Release all workers together. They share the source and the process
# limit. Each handler must finish and return its own verdict to the joiner.
{ printf 'x is "'; head -c 3000000 "$d/b7m.txt"; printf '"\n'; } > "$d/source.txt"
cat > "$d/workers.eigs" <<EIGS
source_text is read_text of "$d/source.txt"
gate is channel of 8
started is channel of 8
define probe(arg) as:
    send of [started, 1]
    recv of gate
    try:
        eval of source_text
    catch e:
        return e.kind
    return "unexpected success"
jobs is []
loop while (len of jobs) < 8:
    append of [jobs, spawn of [probe, 0]]
    recv of started
for job in jobs:
    send of [gate, 1]
for job in jobs:
    print of (thread_join of job)
EIGS
out=$(EIGS_MAX_HEAP=4194304 EIGS_ALLOC_STATS=1 "$bin" "$d/workers.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "concurrent eval"
peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
if [ "$rc" -ne 0 ] || [ "$(grep -v '^eigs-alloc-stats' <<< "$out")" != "$(printf 'limit\n%.0s' {1..8})" ] ||
   [ -z "$peak" ] || [ "$peak" -gt $((4194304 + 16777216)) ]; then
    printf 'FAIL: concurrent eval handlers (rc=%d peak=%s)\n%s\n' "$rc" "$peak" "$out"
    fail=1
fi

# #3182: the row above is refused at the eval charge, before any worker
# allocates. Here the source (300 KB) passes the charge and compiling it
# crosses the limit, so N front ends hold the process several MiB past
# it at once. Workers that are not compiling, their handlers and main's
# join must not be raised for that storage: every try catches once, no
# error escapes, and main finishes. Two runs at 4 and at 8 workers. Before
# the fix, 4 workers passed 1 or 2 runs in 20 and 8 workers none. The other
# front ends are in tests/test_heap_cap_threads.sh.
python3 -c "open('$d/src_tok.txt','w').write('x is [' + ','.join(['1']*150000) + ']\n')"
for n in 4 8; do
    cat > "$d/compile$n.eigs" <<EIGS
source_text is read_text of "$d/src_tok.txt"
gate is channel of $n
started is channel of $n
define probe(arg) as:
    try:
        send of [started, 1]
        recv of gate
        eval of source_text
    catch e:
        return e.kind
    return "unexpected success"
jobs is []
loop while (len of jobs) < $n:
    append of [jobs, spawn of [probe, 0]]
    recv of started
for job in jobs:
    send of [gate, 1]
for job in jobs:
    try:
        print of (thread_join of job)
    catch e:
        print of "join error"
print of "done"
EIGS
    for run in 1 2; do
        out=$(EIGS_MAX_HEAP=4194304 EIGS_ALLOC_STATS=1 "$bin" "$d/compile$n.eigs" 2>&1)
        rc=$?
        sanitizer_check "$out" "concurrent compile $n"
        peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' <<< "$out")
        got=$(grep -v -e '^eigs-alloc-stats' -e '^heap cap exceeded while compiling' <<< "$out")
        echo "concurrent compile: workers=$n run=$run rc=$rc peak=${peak:-none} limit=4194304"
        if [ "$rc" -ne 0 ] || [ "$got" != "$(printf 'limit\n%.0s' $(seq "$n"); echo done)" ] ||
           [ -z "$peak" ] || [ "$peak" -le 4194304 ] || [ "$peak" -gt $((4194304 + 16777216)) ]; then
            printf 'FAIL: concurrent compile past the limit, %d workers (rc=%d peak=%s)\n%s\n' \
                "$n" "$rc" "$peak" "$out"
            fail=1
        fi
    done
done

# #3145 (review): main's result copy refused at the cap fails main like an
# uncaught throw, so a task it queued never runs.
cat > "$d/mainres.eigs" <<EIGS
b is read_text of "$d/b100k.txt"
q is task_spawn of [print, "queued task ran"]
xs is []
k is 0
loop while k < 70:
    append of [xs, b]
    k is k + 1
return xs
EIGS
out=$(EIGS_MAX_HEAP=4194304 "$bin" "$d/mainres.eigs" 2>&1)
rc=$?
sanitizer_check "$out" "refused main result"
if grep -q 'queued task ran' <<< "$out" || { [ "$rc" -ne 0 ] && ! grep -q 'heap cap exceeded' <<< "$out"; }; then
    printf 'FAIL: refused main result still ran a queued task (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

[ "$fail" -eq 0 ] && echo "PASS: heap cap recovery"
exit "$fail"
