#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")/.."
bin=${1:-src/eigenscript}
source tests/lsan_classify.sh
# Standalone harnesses have no suite leak ledger. Reject all sanitizer
# reports, including recoverable ones alongside the expected status.
expect_refusal() {
    local diagnostics
    diagnostics=$(cat "$d/out" "$d/err")
    if [ "$1" != 3 ] || [ "$(lsan_classify_name "$diagnostics")" != none ]; then
        printf '%s\n' "$diagnostics" >&2
        exit 1
    fi
}
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
cat > "$d/grow.eigs" <<'EIGS'
xs is []
s is "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
i is 0
loop while i < 100000000:
    xs is append of [xs, s + (str of i)]
    i is i + 1
print of "done"
EIGS
{ echo 'try:'; sed 's/^/    /' "$d/grow.eigs"; echo 'catch e:
    print of e.kind
print of "continued"'; } > "$d/caught.eigs"
export EIGS_MAX_HEAP=67108864
rc=0
"$bin" "$d/grow.eigs" > "$d/log" 2>&1 || rc=$?
if [ "$rc" != 1 ] || ! grep -q 'heap cap exceeded' "$d/log"; then
    cat "$d/log"
    echo "unexpected heap failure status $rc"
    exit 1
fi
"$bin" "$d/caught.eigs" > "$d/out"
printf 'limit\ncontinued\n' | diff -u - "$d/out"
"$bin" tests/handles_full.eigs > "$d/out"
grep -Fx 'spawned=255 raises=45 silent=0 joined=255 bad=0' "$d/out"
"$bin" -e "print of (sandbox_run of [read_text of \"$d/grow.eigs\", 100000000, 1100000])" > "$d/out"
grep -F '"ok": false' "$d/out"
grep -F '"kind": "sandbox"' "$d/out"
grep -F 'sandbox memory budget exceeded' "$d/out"
# The number of completed appends identifies the crossing. A successful
# replay exit alone cannot detect a limit delivered on a different append.
cat > "$d/cross.eigs" <<'EIGS'
xs is []
i is 0
try:
    loop while i < 100000000:
        xs is append of [xs, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" + (str of i)]
        i is i + 1
catch e:
    print of e.kind
print of i
EIGS
export EIGS_MAX_HEAP=16777216
"$bin" "$d/cross.eigs" > "$d/plain"
grep -Fxq limit "$d/plain"
grep -Eq '^[1-9][0-9]*$' "$d/plain"
EIGS_TRACE="$d/run.tape" "$bin" "$d/cross.eigs" > "$d/record"
test -s "$d/run.tape"
EIGS_REPLAY="$d/run.tape" "$bin" "$d/cross.eigs" > "$d/replay"
diff -u "$d/record" "$d/replay"
diff -u "$d/plain" "$d/record"
# A caught missing input must still fail a strict harness. The tape above
# has no N records. Lenient replay keeps the catchable io error.
cat > "$d/missing.eigs" <<'EIGS'
try:
    print of (read_text of "unused")
catch e:
    print of e.kind
EIGS
EIGS_REPLAY="$d/run.tape" EIGS_REPLAY_STRICT=0 "$bin" "$d/missing.eigs" > "$d/out"
grep -Fxq io "$d/out"
rc=0
EIGS_REPLAY="$d/run.tape" EIGS_REPLAY_STRICT=1 "$bin" "$d/missing.eigs" > "$d/out" 2> "$d/err" || rc=$?
expect_refusal "$rc"
grep -Fq 'no matching recorded N value' "$d/err"

# Sample often enough to cross within one encoder buffer of the limit,
# without writing a 64 KiB record for every append. The quotes alone
# push this value into a continuation record.
printf '%65536s' '' | tr ' ' y > "$d/mid.txt"
cat > "$d/large.eigs" <<EIGS
xs is []
i is 0
try:
    loop while i < 100000000:
        if (i % 128) == 0:
            t is read_text of "$d/mid.txt"
        xs is append of [xs, "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx" + (str of i)]
        i is i + 1
catch e:
    print of e.kind
    print of e.message
print of i
EIGS
"$bin" "$d/large.eigs" > "$d/plain"
grep -Fxq limit "$d/plain"
grep -Fxq 'heap cap exceeded' "$d/plain"
grep -Eq '^[1-9][0-9]*$' "$d/plain"
EIGS_TRACE="$d/large.tape" "$bin" "$d/large.eigs" > "$d/record"
grep -Eq '^N [0-9]+ read_text=@65538:' "$d/large.tape"
diff -u "$d/plain" "$d/record"
EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/large.tape" "$bin" "$d/large.eigs" > "$d/replay"
diff -u "$d/plain" "$d/replay"
# A program that consumes a proper prefix must fail even when it makes
# no replay calls at all. Lenient replay still accepts the shorter run.
echo 'print of "nothing read"' > "$d/none.eigs"
echo "print of (read_text of \"$d/none.eigs\")" > "$d/once.eigs"
EIGS_TRACE="$d/one" "$bin" "$d/once.eigs" > "$d/out"
EIGS_REPLAY="$d/one" EIGS_REPLAY_STRICT=0 "$bin" "$d/none.eigs" > "$d/out"
grep -Fxq 'nothing read' "$d/out"
unread() {
    rc=0
    EIGS_REPLAY="$1" EIGS_REPLAY_STRICT=1 "$bin" "$d/none.eigs" > "$d/out" 2> "$d/err" || rc=$?
    expect_refusal "$rc"
    grep -F "$2" "$d/err"
}
unread "$d/one" "unread N 0 read_text"
# The complete continuation chain belongs to the first unread N.
unread "$d/large.tape" "unread N 0 read_text"
EIGS_TRACE="$d/empty" "$bin" "$d/none.eigs" > "$d/out"
EIGS_REPLAY="$d/empty" EIGS_REPLAY_STRICT=1 "$bin" "$d/none.eigs" > "$d/out"
sed '$d' "$d/empty" > "$d/extra"
printf 'B 1 99 1 0 child 0 1\nE\n' >> "$d/extra"
unread "$d/extra" "unread B 1"
# A standalone continuation is already rejected during framing preflight.
sed '$d' "$d/empty" > "$d/extra"
printf 'C 0 tail\nE\n' >> "$d/extra"
unread "$d/extra" "C 0 tail"

# Scanning for the root read queues the sibling outcome. The declaration
# precedes that outcome and must be identified first.
awk '/^N / {print "B 1 99 1 0 child 0 1"; print "N 1 random=0.5"} {print}' "$d/one" > "$d/ahead"
rc=0
EIGS_REPLAY="$d/ahead" EIGS_REPLAY_STRICT=1 "$bin" "$d/once.eigs" > "$d/out" 2> "$d/err" || rc=$?
expect_refusal "$rc"
grep -Fq "unread B 1" "$d/err"

cat > "$d/cap.eigs" <<EIGS
try:
    print of (read_text of ["$d/mid.txt", 4])
catch e:
    print of e.kind
EIGS
EIGS_TRACE="$d/cap" "$bin" "$d/cap.eigs" > "$d/out"
grep -Fxq io "$d/out"
EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/cap" EIGS_TRACE="$d/copy" "$bin" "$d/cap.eigs" > "$d/out"
grep -Fxq io "$d/out"
test "$(grep -c '^N 0 read_text=65536$' "$d/copy")" = 1

# Reuse the same append cadence with a byte list. Crossing on the same
# read is insufficient: compare both the caught error and the append count.
sed 's/read_text/read_bytes/' "$d/large.eigs" > "$d/bytes.eigs"
for mib in 8 16 32; do
    export EIGS_MAX_HEAP=$((mib * 1048576))
    EIGS_TRACE="$d/bytes.tape" "$bin" "$d/bytes.eigs" > "$d/record"
    grep -Fxq limit "$d/record"
    grep -Fxq 'heap cap exceeded' "$d/record"
    grep -Eq '^[1-9][0-9]*$' "$d/record"
    grep -q '^N 0 read_bytes=@' "$d/bytes.tape"
    EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/bytes.tape" "$bin" "$d/bytes.eigs" > "$d/replay"
    diff -u "$d/record" "$d/replay"
    rm "$d/bytes.tape"
done
# Keep the 128-append cadence. Retain a fixed buffer so the crossing
# exercises growth without filling the tape with identical early calls.
export EIGS_JIT_OFF=1
cadence() {
    local name=$1 expr=$2 pad=$3 strict
    export EIGS_MAX_HEAP=$(($4 * 1048576))
    {
        echo "pad is buffer of $pad"
        sed "s|t is read_text.*|t is $expr|" "$d/large.eigs"
    } > "$d/cadence.eigs"
    "$bin" "$d/cadence.eigs" > "$d/plain"
    grep -Fxq limit "$d/plain"
    grep -Fxq 'heap cap exceeded' "$d/plain"
    grep -Eq '^[1-9][0-9]*$' "$d/plain"
    EIGS_TRACE="$d/cadence.tape" "$bin" "$d/cadence.eigs" > "$d/record"
    diff -u "$d/plain" "$d/record"
    grep -q "^N 0 $name=" "$d/cadence.tape"
    for strict in 1 0; do
        EIGS_REPLAY_STRICT=$strict EIGS_REPLAY="$d/cadence.tape" "$bin" "$d/cadence.eigs" > "$d/replay"
        diff -u "$d/plain" "$d/replay"
    done
}
mkdir "$d/names"
for ((i=0; i<20000; i++)); do
    printf -v name 'f%07d' "$i"
    : > "$d/names/$name"
done
cadence ls "ls of \"$d/names\"" 196608 8
grep -Fq 'N 0 ls=!["limit", "heap cap exceeded"' "$d/cadence.tape"
# Just over a power of two, a doubling list charges for many unused slots.
cadence random_normal 'random_normal of [2049, 1]' 1441792 16

# The reader frees the input before dispatch rechecks the cap. The
# transient charge is visible in the peak even when the result fits.
echo "print of (len of (read_bytes_buf of \"$d/mid.txt\"))" > "$d/buf.eigs"
EIGS_ALLOC_STATS=1 EIGS_TRACE="$d/buf.tape" "$bin" "$d/buf.eigs" > "$d/record" 2> "$d/buf.live"
grep -Fxq 65536 "$d/record"
EIGS_ALLOC_STATS=1 EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/buf.tape" "$bin" "$d/buf.eigs" > "$d/replay" 2> "$d/buf.replay"
diff -u "$d/record" "$d/replay"
for mode in live replay; do
    cat "$d/buf.$mode" >&2
    sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' "$d/buf.$mode" > "$d/peak.$mode"
done
test -s "$d/peak.live"
diff -u "$d/peak.live" "$d/peak.replay"

# Nonseekable readers must hold the same tracked input at conversion.
# A refused buffer records a raise. A failed list build records the
# entire input so replay can reproduce the same growth requests.
export EIGS_MAX_HEAP=9500000
for reader in read_bytes read_bytes_buf; do
    cat > "$d/stream.eigs" <<EIGS
try:
    x is $reader of "/dev/stdin"
    print of (len of x)
catch e:
    print of e.kind
EIGS
    dd if=/dev/zero bs=65536 count=16 2>"$d/dd.log" |
        EIGS_TRACE="$d/stream.tape" "$bin" "$d/stream.eigs" > "$d/record"
    grep -Eq '^(1048576|limit)$' "$d/record"
    if [ "$reader" = read_bytes_buf ] && grep -Fxq limit "$d/record"; then
        grep -Fq 'N 0 read_bytes_buf=!["limit", "heap cap exceeded"' "$d/stream.tape"
    else
        grep -q "^N 0 $reader=@" "$d/stream.tape"
    fi
    EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/stream.tape" EIGS_TRACE="$d/stream.copy" "$bin" "$d/stream.eigs" > "$d/replay"
    diff -u "$d/record" "$d/replay"
    EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/stream.copy" "$bin" "$d/stream.eigs" > "$d/replay"
    diff -u "$d/record" "$d/replay"
done
# A refused generator can retain only a prefix. Replay needs the full
# sample count to trigger the same refusal, including across audio chunks.
export EIGS_MAX_HEAP=2097152
for expr in 'random_normal of [270000, 1]' 'audio_noise of [6.2, 0.3]'; do
    cat > "$d/sample.eigs" <<EIGS
try:
    x is $expr
    print of (len of x)
catch e:
    print of e.kind
EIGS
    EIGS_TRACE="$d/sample.tape" "$bin" "$d/sample.eigs" > "$d/record"
    grep -Fxq limit "$d/record"
    grep -q "^N 0 ${expr%% *}=" "$d/sample.tape"
    EIGS_REPLAY_STRICT=1 EIGS_REPLAY="$d/sample.tape" "$bin" "$d/sample.eigs" > "$d/replay"
    diff -u "$d/record" "$d/replay"
done
echo "PASS: heap budget"
