#!/usr/bin/env bash
# EIGS_MAX_HEAP while threads compile (#3182): what one thread holds while it
# compiles source raises no other thread, and never escapes a try. The row the
# issue names is in tests/test_heap_cap_recovery.sh. These cover the REPL and
# every front end a program can call, both sides of a compile, and a thread's
# own growth. tests/test_heap_units.c asks each check directly and covers the
# embedding front end; tests/test_http_server.sh (HS44-HS46) covers routes and
# auth sources.
set -u
# The rows count to the byte what a program holds without these.
unset EIGS_OBS_FORCE EIGS_TRACE EIGS_REPLAY EIGS_REPLAY_STRICT
cd "$(dirname "$0")/.."
bin=${1:-src/eigenscript}
case $bin in /*) ;; *) bin=$PWD/$bin ;; esac   # the import rows run from $d
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
fail=0
. tests/lsan_classify.sh || { echo "FAIL: cannot load tests/lsan_classify.sh"; exit 1; }
declare -F lsan_classify >/dev/null || { echo "FAIL: lsan_classify undefined"; exit 1; }
MIB=1048576

# A build that raises a worker outside its try can leave the others waiting
# for it, so a hang must fail its row.
bounded() {
    if command -v timeout >/dev/null 2>&1; then timeout "${HEAP_ROW_SECONDS:-120}" "$@"
    elif command -v gtimeout >/dev/null 2>&1; then gtimeout "${HEAP_ROW_SECONDS:-120}" "$@"
    else "$@"; fi
}

# check LABEL LIMIT MIN MAX WANT PROGRAM: status 0, exactly WANT on stdout, no
# sanitizer report, and MIN < peak <= MAX (bytes). Where a row is about storage
# past the limit, MIN shows that the process got there. MAX is limit + 16 MiB
# where several threads compile: together they stay near the stop level.
# stderr may hold the front end's own notices.
# With an empty PROGRAM the REPL reads $d/repl.txt. It prints prompts and
# every value, and reports a refused input only on stderr, so WANT is then its
# last line without the prompt, and any refusal.
check() {
    local out rc peak got
    out=$(cd "$d" && EIGS_MAX_HEAP=$2 EIGS_ALLOC_STATS=1 bounded "$bin" ${6:+"$6"} 2>"$d/err" < "$d/repl.txt")
    rc=$?
    lsan_classify "$out
$(cat "$d/err")"
    [ $? -eq 1 ] && { echo "FAIL: sanitizer diagnostic in $1"; fail=1; }
    peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' "$d/err")
    got=$out
    [ -z "$6" ] && got=$(sed -n 's/^.*\(caught [0-9]*\)$/\1/p' <<< "$out"; grep 'heap cap' "$d/err")
    if [ "$rc" -ne 0 ] || [ "$got" != "$5" ] || [ -z "$peak" ] ||
       [ "$peak" -le "$3" ] || [ "$peak" -gt "$4" ]; then
        printf '  FAIL: %s (rc=%d peak=%s limit=%s)\n%s\n' "$1" "$rc" "${peak:-none}" "$2" "$out"
        grep -v '^eigs-alloc-stats' "$d/err" | head -8
        fail=1
    else
        echo "  PASS: $1 (peak=$peak limit=$2)"
    fi
}
: > "$d/repl.txt"

# Sources for a 4 MiB limit. `over` passes the 8 MiB stop level, so its front
# end is refused. `mid` peaks at about 6.2 MB: past the limit, but below the
# stop level, so it compiles and runs. `parse` does the same for try_parse,
# which makes no bytecode (6.1 MB). `noted` is a 3 MB text, of which only its
# copy in the bytecode fits.
python3 - "$d" <<'PY'
import json, os, sys
d = sys.argv[1]
over = 'x is [' + ','.join(['1'] * 150000) + ']\n'
mid = ''.join('x is %d\n' % i for i in range(7000))
open(d + '/over.eigs', 'w').write(over)
open(d + '/mid.eigs', 'w').write(mid)
open(d + '/literal.eigs', 'w').write('len of "' + 'a' * 8000 + '"\n')
open(d + '/parse.eigs', 'w').write(''.join('x is %d\n' % i for i in range(10000)))
for i in range(4):
    open(d + '/mid%d.eigs' % i, 'w').write(mid)
open(d + '/long.eigs', 'w').write(''.join('x is %d\n' % i for i in range(41000)))
# One list literal of 650 strings of 4,000 bytes. A front end is only stopped
# between tokens and statements, and compiling this one statement takes the
# process to about 13.5 MB at a 4 MiB limit, past the hard bound (limit + 8 MiB).
open(d + '/giant.eigs', 'w').write(
    'x is [' + ','.join('"%06d%s"' % (i, 's' * 3994) for i in range(650)) + ']\n')
# A text that alone passes the stop level.
open(d + '/text.eigs', 'w').write('#' * 15000000 + '\nx is 1\n')
# The bytecode keeps a copy of this text, and holds it for a millisecond.
open(d + '/copied.eigs', 'w').write('#' * 1500000 + '\nusleep of 1000\n')
open(d + '/noted.eigs', 'w').write('#' * 3000000 + '\nx is 1\n')
# Three sources that are rejected after they compile, or while they do: two
# ask for history (0.85 MB of bytecode each), one spends a sandbox's bytes.
many = ''.join('y%d is %d\n' % (i, i) for i in range(1200))
open(d + '/asks.txt', 'w').write(many + 'print of (report of x)\n')
open(d + '/history.eigs', 'w').write('x is 1\n' + many + 'prev of x\n')
open(d + '/ones.eigs', 'w').write('x is 1\n' * 8000)
# A REPL block of 140 lists, which takes about 3.8 MB to compile and keeps
# 0.4 MB.
open(d + '/block.txt', 'w').write(
    'if true:\n' + ''.join('    a%d is [%s0]\n' % (j, '0, ' * 100) for j in range(140)) + '\n')
# A package whose manifest holds 160,000 objects. None of its values is large
# enough for a check of its own.
wide = d + '/eigs_modules/wide'
os.makedirs(wide)
open(d + '/eigs.json', 'w').write('{"name": "app"}')
open(wide + '/wide.eigs', 'w').write('x is 1\n')
open(wide + '/eigs.json', 'w').write(
    json.dumps({'name': 'wide', 'lists': [[[{'a': 1}] * 100] * 40] * 40}))
# One whose manifest is as large as that text.
os.makedirs(d + '/eigs_modules/heavy')
open(d + '/eigs_modules/heavy/heavy.eigs', 'w').write('x is 1\n')
open(d + '/eigs_modules/heavy/eigs.json', 'w').write(' ' * 15000000 + '{}')
PY

# Every front end a worker can run, eight at once, all refused. `package` is an
# import that refuses the manifest of its package. Each try must catch exactly
# once. The worker then builds a 10 KB string and returns it: requests of 4 KB
# and more are checked before they are made, and neither that check, in the
# worker or in main's join, nor the one at dispatch may count what the other
# seven still hold. Once they are joined the whole budget is back: main can fill
# as much as it could before (within 5%).
sandbox='sandbox_run of [source_text, 1000000, 1073741824, 100000000]'
for site in eval try_parse load_file import package sandbox_run; do
    case $site in
        eval) body='eval of source_text' ;;
        try_parse) body='try_parse of source_text' ;;
        load_file) body='load_file of "over.eigs"' ;;
        import) body='import over' ;;
        package) body='import wide' ;;
        sandbox_run) body="kind is ($sandbox).error.kind" ;;
    esac
    cat > "$d/refused.eigs" <<EIGS
define fill(arg) as:
    head is []
    n is 0
    try:
        loop while true:
            head is [head, "abcdefghijklmnopqrstuvwxyz"]
            n is n + 1
    catch e:
        head is null
    return n
source_text is read_text of "over.eigs"
before is fill of 0
gate is channel of 8
started is channel of 8
define probe(arg) as:
    kind is "no limit"
    try:
        send of [started, 1]
        recv of gate
        $body
    catch e:
        kind is e.kind
    loop while (len of kind) < 6000:
        kind is kind + kind
    return kind
jobs is []
loop while (len of jobs) < 8:
    append of [jobs, spawn of [probe, 0]]
    recv of started
for job in jobs:
    send of [gate, 1]
for job in jobs:
    try:
        verdict is thread_join of job
        print of verdict[0:5]
    catch e:
        print of "join error"
drift is abs of ((fill of 0) - before)
if drift * 20 < before:
    print of "budget restored"
else:
    print of f"budget drift {drift} of {before}"
EIGS
    check "$site refused on 8 workers" $((4 * MIB)) $((4 * MIB)) $((20 * MIB)) \
        "$(printf 'limit\n%.0s' 1 2 3 4 5 6 7 8; echo 'budget restored')" refused.eigs
done

# The same front ends compiling the source that fits, on the main thread,
# beside a worker that evaluates small units and allocates. Nobody is refused.
# The small unit holds one 8 KB literal: a front end checks storage that large
# before making it, and for a small source those checks leave out the other
# unit too.
# The compiling thread is not refused either: its tokens and tree are released
# before its code has to fit. It holds 0.8 MB of values, so that the code would
# not fit if only the tree were kept.
for site in eval try_parse load_file import sandbox_run; do
    text=mid
    case $site in
        eval) body='eval of source_text' ;;
        try_parse) body='try_parse of source_text'; text=parse ;;
        load_file) body='load_file of "mid.eigs"' ;;
        import) body=$'import mid0\n        import mid1\n        import mid2\n        import mid3' ;;
        sandbox_run) body="if not ($sandbox).ok:"$'\n            refused is refused + 1' ;;
    esac
    cat > "$d/beside.eigs" <<EIGS
source_text is read_text of "$text.eigs"
literal is read_text of "literal.eigs"
ready is channel of 1
stop is channel of 1
define quiet(arg) as:
    caught is 0
    send of [ready, 1]
    going is 1
    loop while going:
        try:
            pad is "v" + (str of (eval of literal))
            loop while (len of pad) < 6000:
                pad is pad + pad
        catch e:
            caught is caught + 1
        stopped is try_recv of stop
        if stopped[0]:
            going is 0
    return caught
job is spawn of [quiet, 0]
recv of ready
held is buffer of 100000
refused is 0
turn is 0
loop while turn < 4:
    try:
        $body
    catch e:
        refused is refused + 1
    turn is turn + 1
send of [stop, 1]
print of f"refused {refused}"
caught is thread_join of job
print of f"caught {caught}"
EIGS
    check "$site compiled beside a worker" $((4 * MIB)) $((4 * MIB)) $((8 * MIB)) \
        $'refused 0\ncaught 0' beside.eigs
done

# The REPL's own thread compiles its input beside a worker it spawned. It holds
# 2.4 MB, for the same reason.
{
    cat <<'EIGS'
ready is channel of 1
stop is channel of 1
define quiet(arg) as:
    caught is 0
    send of [ready, 1]
    going is 1
    loop while going:
        try:
            pad is "v"
            loop while (len of pad) < 6000:
                pad is pad + pad
        catch e:
            caught is caught + 1
        stopped is try_recv of stop
        if stopped[0]:
            going is 0
    return caught

job is spawn of [quiet, 0]
started is recv of ready
held is buffer of 300000
EIGS
    cat "$d/block.txt" "$d/block.txt"
    echo 'sent is send of [stop, 1]'
    echo 'caught is thread_join of job'
    echo 'print of f"caught {caught}"'
} > "$d/repl.txt"
check "REPL input compiled beside a worker" $((4 * MIB)) $((4 * MIB)) $((8 * MIB)) \
    'caught 0' ''

# A unit covers the compile only: what the compiled code allocates while it
# runs counts for every thread. The code takes 3 MiB and waits, and a worker's
# request for 1.5 MiB must then be refused. A module sees no caller's channel,
# so each side signals with a file; neither waits longer than about 10 s.
wait_for() {   # wait_for FILE INDENT: the lines of code that wait for it
    printf '%swaits is 0\n%sloop while waits < 10000 and not (file_exists of "%s"):\n' "$2" "$2" "$1"
    printf '%s    usleep of 1000\n%s    waits is waits + 1\n' "$2" "$2"
}
hold() {   # hold INDENT: the code that holds storage while it runs
    printf '%sheld is buffer of 393216\n%swrite_text of ["held.txt", "1"]\n' "$1" "$1"
    wait_for claimed.txt "$1"
}
hold '' > "$d/hold.eigs"
{
    echo 'define claim(arg) as:'
    wait_for held.txt '    '
    cat <<'EIGS'
    caught is 0
    try:
        b is buffer of 196608
    catch e:
        caught is 1
    write_text of ["claimed.txt", "1"]
    return caught

job is spawn of [claim, 0]
EIGS
} > "$d/claim.txt"
join='caught is thread_join of job
print of f"caught {caught}"'
for site in eval load_file import; do
    case $site in
        eval) body='eval of (read_text of "hold.eigs")' ;;
        load_file) body='load_file of "hold.eigs"' ;;
        import) body='import hold' ;;
    esac
    rm -f "$d/held.txt" "$d/claimed.txt"
    { cat "$d/claim.txt"; printf '%s\n%s\n' "$body" "$join"; } > "$d/holds.eigs"
    check "$site holds storage while it runs" $((4 * MIB)) $((3 * MIB)) $((5 * MIB)) \
        'caught 1' holds.eigs
done
rm -f "$d/held.txt" "$d/claimed.txt"
{ cat "$d/claim.txt"; echo 'if true:'; hold '    '; printf '\n%s\n' "$join"; } > "$d/repl.txt"
check "REPL input holds storage while it runs" $((4 * MIB)) $((3 * MIB)) $((5 * MIB)) \
    'caught 1' ''
# Sandboxed code cannot signal. It holds its buffer for a while, again and
# again, until the worker has been refused.
cat > "$d/holds.eigs" <<'EIGS'
refused is channel of 1
stop is channel of 1
define claim(arg) as:
    going is 1
    loop while going:
        try:
            b is buffer of 196608
            b is null
        catch e:
            send of [refused, 1]
            return 1
        stopped is try_recv of stop
        if stopped[0]:
            going is 0
    return 0
job is spawn of [claim, 0]
work is "held is buffer of 393216\ni is 0\nloop while i < 100000:\n    i is i + 1"
seen is try_recv of refused
turn is 0
loop while turn < 100 and not seen[0]:
    sandbox_run of [work, 100000000, 1073741824, 100000000]
    seen is try_recv of refused
    turn is turn + 1
send of [stop, 1]
caught is thread_join of job
print of f"caught {caught}"
EIGS
check "sandbox_run holds storage while it runs" $((4 * MIB)) $((3 * MIB)) $((6 * MIB)) \
    'caught 1' holds.eigs

# What compiled code keeps has to fit before the code runs, and it is refused
# where it was compiled. Eight workers run a source of 1.5 MB, which the
# bytecode keeps a copy of, over and over. Only one copy fits beside the 1.5 MB
# that main holds, and each run keeps it for a while: some are refused, and
# each of those catches once. The handler allocates for as long as the others
# hold theirs: were a copy that does not fit let in, that would raise it again.
# tests/test_heap_units.c asks each front end.
for site in eval load_file; do
    case $site in
        eval) body='eval of held' ;;
        load_file) body='load_file of "copied.eigs"' ;;
    esac
    cat > "$d/copies.eigs" <<EIGS
held is read_text of "copied.eigs"
gate is channel of 8
define probe(arg) as:
    local refused is 0
    local turn is 0
    recv of gate
    loop while turn < 20:
        turn is turn + 1
        try:
            $body
        catch e:
            refused is refused + 1
            for step in range of 20:
                usleep of 100
                local note is f"{e.kind} at step {step}"
    return refused
jobs is []
loop while (len of jobs) < 8:
    append of [jobs, spawn of [probe, 0]]
for job in jobs:
    send of [gate, 1]
escaped is 0
total is 0
for job in jobs:
    try:
        total is total + (thread_join of job)
    catch e:
        escaped is escaped + 1
print of f"escaped {escaped}"
if total > 0 and total < 160:
    print of "some refused, some ran"
else:
    print of f"refused {total} of 160"
EIGS
    check "$site of a source that fits once, on 8 workers" $((4 * MIB)) $((3 * MIB)) $((20 * MIB)) \
        $'escaped 0\nsome refused, some ran' copies.eigs
done
# The REPL too. With 0.25 to 0.3 MB left, the front end refuses the block, not
# the first instruction of its code, and the next line runs. The room has to
# suit every build: a server build starts with more storage in use, and the
# REPL keeps its 64 KB line buffer.
{ echo 'held is buffer of 470000'; cat "$d/block.txt"; echo 'print of "next"'; } > "$d/repl.txt"
check "REPL input that does not fit once compiled" $((4 * MIB)) $((4 * MIB)) $((8 * MIB)) \
    'heap cap exceeded while compiling (EIGS_MAX_HEAP=4194304)' ''
# Short lines can fill what is left. The first one that does not fit leaves the
# rest the room of a handler, or no line could release `held`. The strings take
# 0.35 to 0.7 MB, so they pass the limit but not that room.
python3 - "$d" <<'PY'
import sys
lines = ['held is buffer of 470000']
lines += ['v%d is "%s"' % (i, 'a' * 4000) for i in range(80)]
open(sys.argv[1] + '/repl.txt', 'w').write('\n'.join(lines + ['held is null', 'print of "alive"', '']))
PY
out=$(cd "$d" && EIGS_MAX_HEAP=$((4 * MIB)) bounded "$bin" 2>"$d/err" < "$d/repl.txt")
rc=$?
refused=$(grep -c '^heap cap exceeded while compiling' "$d/err")
lsan_classify "$(cat "$d/err")"
if [ $? -eq 1 ] || [ "$rc" -ne 0 ] || [ "$refused" -lt 1 ] || [ "$refused" -gt 20 ] ||
   ! grep -q 'eigs> alive$' <<< "$out"; then
    echo "  FAIL: REPL input after a refusal (rc=$rc, $refused of 83 lines refused)"
    head -8 "$d/err"
    fail=1
else
    echo "  PASS: REPL input after a refusal ($refused of 83 lines refused)"
fi

# A program that catches the refusal of its source sees nothing else of it.
cat > "$d/quiet.eigs" <<'EIGS'
kept is buffer of 470000
source_text is read_text of "block.txt"
kinds is []
for i in range of 3:
    try:
        eval of source_text
    catch e:
        append of [kinds, e.kind]
print of (join of [kinds, " "])
EIGS
out=$(cd "$d" && EIGS_MAX_HEAP=$((4 * MIB)) bounded "$bin" quiet.eigs 2>&1)
rc=$?
lsan_classify "$out"
if [ $? -eq 1 ] || [ "$rc" -ne 0 ] || [ "$out" != "limit limit limit" ]; then
    printf '  FAIL: caught refusal of evaluated source (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
else
    echo "  PASS: caught refusal of evaluated source"
fi

# Nothing of a source that was refused stays with its thread. Four workers in
# turn evaluate one of 4,000 different numbers and wait. Their bytecode is
# freed, but kept as boxes for reuse, the numbers of three would fill the
# limit, and raise main, which only waits.
python3 - "$d" <<'PY'
import sys
open(sys.argv[1] + '/numbers.txt', 'w').write(
    ''.join('x is %d\ny is %d.5\n' % (10000 + i, i) for i in range(2000)))
PY
cat > "$d/numbers.eigs" <<'EIGS'
source_text is read_text of "numbers.txt"
refused is channel of 1
gate is channel of 4
define probe(arg) as:
    kind is "no limit"
    try:
        eval of source_text
    catch e:
        kind is e.kind
    send of [refused, kind]
    recv of gate
    return 0
jobs is []
loop while (len of jobs) < 4:
    append of [jobs, spawn of [probe, 0]]
    print of (recv of refused)[1]
for job in jobs:
    send of [gate, 1]
for job in jobs:
    thread_join of job
print of "done"
EIGS
check "numbers of a refused source" $MIB $((2 * MIB)) $((6 * MIB)) \
    $'limit\nlimit\nlimit\nlimit\ndone' numbers.eigs

# Past the hard bound, an allocation with no bytecode frame above it cannot
# raise and exits with status 71. Starting and joining a thread makes such
# allocations. Main does both while a worker compiles one statement that holds
# the process past that bound by itself: the worker's bytes are not main's.
cat > "$d/exit71.eigs" <<'EIGS'
finished is channel of 1
define compiler(arg) as:
    kind is "no limit"
    try:
        load_file of "giant.eigs"
    catch e:
        kind is e.kind
    send of [finished, 1]
    return kind
define short(arg) as:
    return 1
turn is 0
loop while turn < 5:
    job is spawn of [compiler, 0]
    waiting is 1
    loop while waiting:
        n is thread_join of (spawn of [short, 0])
        r is try_recv of finished
        if r[0]:
            waiting is 0
    print of (thread_join of job)
    turn is turn + 1
print of "done"
EIGS
check "threads started past the hard bound" $((4 * MIB)) $((12 * MIB)) $((20 * MIB)) \
    $'limit\nlimit\nlimit\nlimit\nlimit\ndone' exit71.eigs

# The text of a file is storage of the unit, so other threads leave it out and
# no bound of theirs holds it. It is refused before it is read: eight workers
# must not hold eight texts (about 120 MB).
for site in 'load_file of "text.eigs"' 'import text' 'import heavy'; do
    cat > "$d/texts.eigs" <<EIGS
gate is channel of 8
started is channel of 8
define probe(arg) as:
    kind is "no limit"
    try:
        send of [started, 1]
        recv of gate
        $site
    catch e:
        kind is e.kind
    return kind
jobs is []
loop while (len of jobs) < 8:
    append of [jobs, spawn of [probe, 0]]
    recv of started
for job in jobs:
    send of [gate, 1]
for job in jobs:
    print of (thread_join of job)
EIGS
    check "$site refused before it is read" $((4 * MIB)) 0 $((8 * MIB)) \
        "$(printf 'limit\n%.0s' 1 2 3 4 5 6 7 8)" texts.eigs
done

# The stop level measures the process, but a source within 512 KiB did not
# take it there. A handler that compiles one, in a sandbox or not, is not
# refused because another thread compiles a large one: that would escape its try.
cat > "$d/small.eigs" <<'EIGS'
finished is channel of 1
define compiler(arg) as:
    kind is "no limit"
    try:
        load_file of "giant.eigs"
    catch e:
        kind is e.kind
    send of [finished, 1]
    return kind
handled is 0
turn is 0
loop while turn < 5:
    job is spawn of [compiler, 0]
    waiting is 1
    loop while waiting:
        try:
            big is buffer of 4194304
        catch e:
            handled is handled + (eval of "0 + 1")
            handled is handled + (sandbox_run of ["0 + 1", 1000, 10000000, 100000]).result
        r is try_recv of finished
        if r[0]:
            waiting is 0
    print of (thread_join of job)
    turn is turn + 1
print of (handled > 10)
EIGS
check "a handler's small eval and sandbox_run beside a large compile" $((4 * MIB)) $((12 * MIB)) $((20 * MIB)) \
    $'limit\nlimit\nlimit\nlimit\nlimit\ntrue' small.eigs

# The others have a bound of their own: growth of 4 KB or more ends once the
# process is at limit + 16 MiB. Left out of every check, a source that takes
# the process to the stop level alone could end up beside a whole limit of
# ordinary storage. Four workers fill theirs at seven points of its compilation,
# which takes a while to stop and to free. Admission and allocation are two
# steps, so each worker may pass the bound by one buffer, and the front end can
# still double a table before it stops (4.5 MiB more, for its line and column
# tables). Without the bound, the process comes to 60 MiB and more.
cat > "$d/bound.eigs" <<'EIGS'
define compiler(started) as:
    send of [started, 1]
    try:
        load_file of "long.eigs"
        return "ran"
    catch e:
        return e.kind
define filler(delay) as:
    usleep of delay
    held is []
    try:
        loop while (len of held) < 60:
            append of [held, buffer of 16000]
    catch e:
        held is null
    return 0
begun is monotonic_ns of null
compiler of (channel of 1)
alone is ((monotonic_ns of null) - begun) / 1000
turn is 1
loop while turn < 8:
    started is channel of 1
    job is spawn of [compiler, started]
    recv of started
    fillers is []
    loop while (len of fillers) < 4:
        append of [fillers, spawn of [filler, alone * turn / 8]]
    for f in fillers:
        thread_join of f
    thread_join of job
    turn is turn + 1
print of "done"
EIGS
check "growth beside a large compile ends at limit + 16 MiB" $((32 * MIB)) $((32 * MIB)) $((56 * MIB)) \
    done bound.eigs

# The objects in a manifest are decoded in proportion to their number, on a
# worker too: this takes a fraction of a second, and minutes if each name is
# looked up in a list of the objects before it.
cat > "$d/package.eigs" <<'EIGS'
define load(arg) as:
    import wide
    return wide.x
print of (thread_join of (spawn of [load, 0]))
EIGS
HEAP_ROW_SECONDS=30 check "a manifest of many objects" $((256 * MIB)) $((32 * MIB)) $((256 * MIB)) 1 package.eigs
# `--pkg check` reads one as well, and says when it does not fit.
out=$(cd "$d" && EIGS_MAX_HEAP=$((4 * MIB)) bounded "$bin" --pkg check wide eigs_modules/wide 2>&1)
rc=$?
if [ "$rc" -eq 1 ] && [ "$out" = 'package wide: eigs.json does not fit under EIGS_MAX_HEAP' ]; then
    echo "  PASS: --pkg check of a manifest that does not fit"
else
    printf '  FAIL: --pkg check of a manifest that does not fit (rc=%d)\n%s\n' "$rc" "$out"
    fail=1
fi

# The text of a file is gone before its code runs as well: the bytecode keeps a
# copy, and both do not fit. The program itself is no different.
for site in 'load_file of "noted.eigs"' 'import noted'; do
    printf '%s\nprint of "ran"\n' "$site" > "$d/noted_once.eigs"
    check "${site%% *} of a large text that fits once compiled" $((4 * MIB)) $((4 * MIB)) $((8 * MIB)) \
        ran noted_once.eigs
done
check "a program that fits once compiled" $((3 * MIB)) $((3 * MIB)) $((7 * MIB)) '' mid.eigs
check "a program with a large text that fits once compiled" $((4 * MIB)) $((4 * MIB)) $((8 * MIB)) '' noted.eigs

# Code that is rejected for another reason will not run, so it is not asked to
# fit: near the limit it keeps the error it has elsewhere. load_file and import
# reject a module that reads history the program did not keep. For that, the
# module must not read any when the program is compiled: it is rewritten later.
echo 'y is 1' > "$d/asks.eigs"
cat > "$d/rejected.eigs" <<'EIGS'
x is 1
loop while x < 1000000:
    x is x * 3
write_text of ["asks.eigs", read_text of "asks.txt"]
define attempt(site) as:
    try:
        if site == "load_file":
            load_file of "asks.eigs"
        else:
            import asks
        return "ran"
    catch e:
        return e.kind
define sandboxed(name, bytes) as:
    local source is read_text of name
    local r is sandbox_run of [source, 1000000, 1048576 + bytes * (len of source), 100000000]
    return r.error.message
held is buffer of 440000
print of (attempt of "load_file")
print of (attempt of "import")
print of (sandboxed of ["history.eigs", 100000])
held is null
held is buffer of 400000
print of (sandboxed of ["ones.eigs", 128])
EIGS
check "code rejected for another reason near the limit" $((4 * MIB)) $((4 * MIB)) $((12 * MIB)) \
    "$(printf '%s\n' io io 'sandbox source cannot access temporal history' \
        'source compile budget exceeded (max_bytes=8216576)')" rejected.eigs

# The tape says what an import did to the collector, to which a worker that ends
# hands what it leaves. The import must not read counts that the worker is
# writing: a TSan build reports it.
echo 'x is 1' > "$d/tiny.eigs"
cat > "$d/ends.eigs" <<'EIGS'
define ends(n) as:
    local made is [n]
    local also is made
    also is null
    return n
define imports(n) as:
    loop while n > 0:
        import tiny
        n is n - 1
    return 0
readers is [spawn of [imports, 500], spawn of [imports, 500]]
sum is 0
loop while sum < 200:
    local jobs is [spawn of [ends, i] for i in range of 4]
    for job in jobs:
        sum is sum + (thread_join of job)
for reader in readers:
    sum is sum + (thread_join of reader)
print of sum
EIGS
export EIGS_TRACE="$d/ends.tape"
check "recorded imports beside workers that end" $((32 * MIB)) 0 $((32 * MIB)) 204 ends.eigs
unset EIGS_TRACE
export EIGS_REPLAY="$d/ends.tape" EIGS_REPLAY_STRICT=1
check "the same imports from the tape" $((32 * MIB)) 0 $((32 * MIB)) 204 ends.eigs
unset EIGS_REPLAY EIGS_REPLAY_STRICT

# None of this exempts a thread's own growth. A list grown inside a try is
# refused at the limit, and sixteen workers keeping small evals open must not
# let it grow further than it could alone (within 2%). Everything held then is
# ordinary storage, which counts for every thread, so a worker or a join here
# may raise too; the verdict is read after the last join.
cat > "$d/grower.eigs" <<'EIGS'
ready is channel of 16
stop is channel of 16
nodes is channel of 1
define grower(arg) as:
    head is []
    n is 0
    try:
        loop while true:
            head is [head, "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"]
            n is n + 1
    catch e:
        head is null
        send of [nodes, n]
define worker(arg) as:
    send of [ready, 1]
    going is 1
    loop while going:
        try:
            eval of "y is 1"
        catch e:
            k is 0
        stopped is try_recv of stop
        if stopped[0]:
            going is 0
grower of 0
alone is recv of nodes
jobs is []
loop while (len of jobs) < 16:
    append of [jobs, spawn of [worker, 0]]
    recv of ready
growing is spawn of [grower, 0]
try:
    thread_join of growing
catch e:
    k is 0
for job in jobs:
    try:
        send of [stop, 1]
    catch e:
        k is 0
for job in jobs:
    try:
        thread_join of job
    catch e:
        k is 0
beside is try_recv of nodes
if beside[0] and beside[1] * 50 <= alone[1] * 51:
    print of "no further"
else:
    print of f"{alone} {beside}"
EIGS
check "own growth beside open units" $((8 * MIB)) $((8 * MIB)) $((16 * MIB)) \
    'no further' grower.eigs

[ "$fail" -eq 0 ] && echo "PASS: heap cap with compiling threads"
exit "$fail"
