#!/bin/bash
# Per-request leak gate for ext_http.c (#731, #752; dual-metric under #770).
#
# WHY NOT A SANITIZER: LeakSanitizer reports from an atexit handler, and this
# server is torn down with `kill` against no SIGTERM handler, so LSan never runs
# in the server process. `make asan-http` compiles ext_http.c under ASan and
# catches use-after-free / overflow / UB — those report at the moment of the bug
# — but a per-request LEAK is invisible to it. #731 sat in the request path of
# `shared_incr` while the ASan suite reported 32/32 green. Process-level memory
# accounting is the instrument that works on a process that dies by signal.
#
# RSS1-3 on glibc >= 2.33 check both metrics and fail if either trips.
# Other Linux builds retain the RSS measurements and report the heap skip.
#
#   HEAP LEG — mallinfo2().uordblks (live arena bytes), sampled from the
#   server by the test-only http_heap_sample.c observer between batches
#   (#2364). SEES: the arena class — malloc'd Values and other sub-mmap-threshold
#   allocations. Immune to resident free-heap slack, which is what blinded the
#   old RSS-only gate: #770 showed the literal #731 shape (a dropped
#   val_decref in builtin_shared_incr, 72 heap B/req) passing the RSS gate at
#   0 kB over the whole 1000 + 3x2000 window, while uordblks shows ~144 kB in
#   the very first 2000-request batch. BLIND TO: non-arena memory — direct
#   mmap allocations (at/above glibc's dynamic mmap threshold) and thread
#   stacks. Measured: a 512 kB/req direct-mmap leak moves uordblks 0/0/0 kB.
#
#   RSS LEG — VmRSS from /proc. SEES: exactly the non-arena class the heap leg
#   misses — the same 512 kB/req direct-mmap leak is ~1 GB per batch of 2000
#   (measured 1024024/1024000/1024000 kB); a plain malloc(512kB) leak is also
#   caught because glibc's dynamic mmap threshold pulls those chunks back into
#   the arena. BLIND TO: small arena-class leaks inside the heap-slack
#   absorption window (the #770 case above: 72 B/req invisible for tens of
#   thousands of requests) — that is the heap leg's job, at a 64 kB threshold.
#
# Neither leg alone covers both classes; replacing one with the other trades
# one blind spot for another. The 72 B/req Value leak and the 512 kB/req mmap
# leak each trip exactly one leg and pass the other — the blind spots are
# disjoint, so the union is what ships.
#
#   RSS1  shared_incr: the counter path the builtin exists for. Leaked two
#         Values per call (a parsed JSON Value on both the success and the
#         type-mismatch path, plus the make_float handed to eigs_json_encode).
#   RSS2  http_route_authed with a shared-store auth source: leaked the parsed
#         `require_auth` Value on every authenticated request. Same class, found
#         while auditing the other eigs_json_parse_value call sites for #731.
#
# METHOD: measure between two STEADY-STATE checkpoints, never baseline-to-end.
# The first requests against a fresh server also carry one-time live
# allocations (arena warmup, ~1.4 MB when #731 was measured; ~20 MB of
# first-request allocator setup visible in uordblks), which dwarfs the real
# leak rate and would make any baseline-to-end threshold meaningless. So: warm
# up, sample A, drive a measured batch, sample B, and assert B-A.
#
# RSS1-3 use curl's [1-N] globbing, one process per batch.
# The query string differs per request but the router
# matches on path, so every one hits the route under test.
set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/.." && pwd)/src"
EIGS="$SRC_DIR/eigenscript"

PASS=0
FAIL=0
ok()   { echo "  PASS: $1"; PASS=$((PASS+1)); }
fail() { echo "  FAIL: $1${2:+ ($2)}"; FAIL=$((FAIL+1)); }

median3() { printf '%s\n%s\n%s\n' "$1" "$2" "$3" | sort -n | sed -n 2p; }
max3()    { printf '%s\n%s\n%s\n' "$1" "$2" "$3" | sort -n | tail -1; }

# Verdict over three consecutive measured batches (kB each), against the
# threshold of the leg being judged ($1). Echoes the reason and returns
# 0 = clean, 1 = leak. Kept as a pure function of the four numbers so it can
# be self-tested against planted faults below without a server.
leak_verdict() {
    local thr="$1" g1="$2" g2="$3" g3="$4" med hi
    med=$(median3 "$g1" "$g2" "$g3")
    hi=$(max3 "$g1" "$g2" "$g3")
    if [ "$med" -gt "$thr" ]; then
        echo "leaked ${med} kB over ${MEASURE} reqs ($(( med * 1024 / MEASURE )) B/req; threshold ${thr} kB; batches ${g1}/${g2}/${g3} kB — the median batch grew, so this is a leak, not a one-off step)"
        return 1
    fi
    if [ "$hi" -gt "$thr" ]; then
        echo "steady-state growth ${med} kB over ${MEASURE} reqs (<= ${thr} kB; batches ${g1}/${g2}/${g3} kB — the ${hi} kB batch is one-off startup growth, absorbed by the median)"
    else
        echo "steady-state growth ${med} kB over ${MEASURE} reqs (<= ${thr} kB; batches ${g1}/${g2}/${g3} kB)"
    fi
    return 0
}

# The verdict calibration runs independently of the live HTTP workload.
if [ "${1:-}" = --selftest ]; then
    MEASURE=2000
    # Self-test the verdict against planted faults, in BOTH directions and on BOTH
    # legs. A gate is only evidence if a real fault turns it red and a known
    # non-fault does not, and neither half can be checked by watching it pass on a
    # healthy binary: #765 shipped a rule that was green here and false-failed CI
    # within a day. These are the real numbers — the two leak rates this gate was
    # built to catch, the one-off step that produced run 30439602640's phantom
    # leak, and the non-arena mmap class that is the heap leg's documented blind
    # spot (#770).
    st_fail=0
    expect_verdict() { # $1 = threshold kB, $2 = clean|leak, $3 = label, $4 $5 $6 = batch kB
        local thr="$1" want="$2" label="$3" got
        if leak_verdict "$thr" "$4" "$5" "$6" >/dev/null 2>&1; then got=clean; else got=leak; fi
        if [ "$got" != "$want" ]; then
            echo "    verdict self-test: '$label' (thr $thr, ${4}/${5}/${6} kB) expected $want, got $got"
            st_fail=$((st_fail + 1))
        fi
    }
    # Heap leg (threshold 64 kB): the arena class it must catch, and the one-off
    # growth it must absorb.
    expect_verdict 64 clean "flat, leak-free"                          0 0 0
    expect_verdict 64 clean "sub-threshold page jitter"                8 0 16
    expect_verdict 64 clean "arena step in batch 1"                 2856 0 0
    expect_verdict 64 clean "arena step in batch 2 (run 30439602640)"  0 2876 0
    expect_verdict 64 clean "arena step in batch 3"                   0 0 2668
    expect_verdict 64 clean "RSS can fall as well as rise"         -1204 0 1204
    expect_verdict 64 leak  "#731 shared_incr, 160 B/req"            312 312 312
    expect_verdict 64 leak  "#752 authed route, 136 B/req"           265 265 265
    expect_verdict 64 leak  "a real leak WITH a step on top"         312 3000 312
    expect_verdict 64 leak  "leak at 1472 B/req sustained"          2876 2876 2876
    # RSS leg (threshold 4096 kB): the non-arena class it must catch, and the
    # arena-step class it must NOT catch even when steps land in two batches.
    expect_verdict 4096 clean "arena steps in two batches"          2876 2876 0
    expect_verdict 4096 clean "sub-threshold RSS drift"             1000 2000 500
    expect_verdict 4096 clean "single arena step"                      0 2856 0
    expect_verdict 4096 leak  "512 kB/req direct-mmap leak (#770)"  1024000 1024000 1024000
    expect_verdict 4096 leak  "mmap leak with an arena step on top" 1024000 2876 1024000
    if [ "$st_fail" -eq 0 ]; then
        ok "verdict self-test: 15 planted faults classified correctly (9 clean, 6 leak)"
    else
        fail "verdict self-test: $st_fail planted fault(s) misclassified" \
             "the gate's decision rule is wrong — its verdicts above are not evidence"
    fi

    echo "HTTP_RSS_SELFTEST: $PASS passed, $FAIL failed"
    [ "$FAIL" -eq 0 ]
    exit $?
fi

if ! command -v curl >/dev/null 2>&1; then
    echo "  SKIP: curl not available"
    echo "HTTP_RSS: 0 passed, 0 failed (skipped)"
    exit 0
fi

if [ ! -r /proc/self/status ]; then
    echo "  SKIP: /proc not available (VmRSS unreadable on this platform)"
    echo "HTTP_RSS: 0 passed, 0 failed (skipped)"
    exit 0
fi

# MUST NOT run against a sanitizer build. ASan's redzones, quarantine and
# allocator metadata make RSS climb on their own: the FIXED binary measures
# 0 kB growth built with `make http` and 1108 kB (567 B/req) built with
# `make asan-http`. That is instrument overhead, not a leak, and it would
# false-fail this gate in CI's asan-http step. RSS growth is only meaningful
# on a release build.
# TSan too (#1411 review): its shadow memory and per-thread metadata move RSS the same way,
# and the tsan-http CI lane runs this section.
if grep -qaE "__asan_init|__tsan_init" "$EIGS" 2>/dev/null; then
    echo "  SKIP: sanitizer build — RSS growth is dominated by sanitizer overhead, not leaks"
    echo "HTTP_RSS: 0 passed, 0 failed (skipped)"
    exit 0
fi

WARMUP=1000     # discarded: absorbs one-time live allocations (arena/setup)
MEASURE=2000    # the batch B-A is measured over
# HEAP leg threshold. Pre-fix leak rates were ~160 B/req (RSS1) and ~136 B/req
# (RSS2) — i.e. ~320 kB and ~270 kB of LIVE heap per MEASURE batch, and
# uordblks sees every byte of them from the first batch on (no slack
# absorption). The #770 planted fault (a dropped val_decref, 72 B/req) shows
# ~144 kB per batch. Post-fix all measure ~0 kB. 64 kB sits ~2x under the
# smallest fault this gate must catch and well above checkpoint jitter
# (per-checkpoint samples are single integers read between batches, with no
# request in flight).
THRESHOLD_KB=64
# RSS leg threshold. This leg exists for the NON-ARENA class the heap leg
# cannot see (direct mmap, thread stacks); per-request leaks of that class are
# megabytes per batch (a 512 kB/req direct-mmap probe: ~1,024,000 kB per
# 2000-req batch), so the threshold's only job is to stay clear of the ONE-OFF
# per-thread-arena step: ~2.7 MB, largest observed 2876 kB (CI run
# 30439602640), reproduced on a clean binary as VmRSS 28/1396/0 kB while
# uordblks read 0/0/0. The median-of-three absorbs a step landing in ONE
# batch; 4096 kB adds ~1.4x headroom over the largest observed step in case
# steps land in TWO of the three batches, while any non-arena leak above
# ~2 KiB/req still trips it. Do NOT lower this to sharpen the RSS leg against
# arena-class leaks — that is the heap leg's job, at 64 kB.
RSS_THRESHOLD_KB=4096

# A private pipe pair on descriptors 7 and 8 connects this test and its
# server. The sampler needs no language API. Probe availability separately
# so a broken build or sampler cannot turn a failed measurement into a skip.
scratch=$(mktemp -d /tmp/eigs-rss-XXXXXXXX) || exit 1
trap 'rm -rf "$scratch"' EXIT
observer=
if getconf GNU_LIBC_VERSION 2>/dev/null | awk -F'[ .]' '$1=="glibc" && ($2>2 || $2==2 && $3>=33) {ok=1} END {exit !ok}'; then
    WERROR_FLAGS_FILE="$TESTS_DIR/../tools/werror_flags.txt"
    . "$TESTS_DIR/../tools/read_werror_flags.sh"
    observer="$scratch/heap.so"
    if ! cc $WERROR_FLAGS -shared -fPIC -pthread "$TESTS_DIR/http_heap_sample.c" -o "$observer" ||
       ! mkfifo "$scratch/request" "$scratch/reply"; then
        fail "RSS heap instrument setup"
        exit 1
    fi
    exec 7<>"$scratch/request" 8<>"$scratch/reply" || exit 1
else
    echo "  SKIP: RSS1-3 heap measurements require glibc 2.33+ (mallinfo2); measuring RSS only"
fi

# A completed response can precede thread teardown. Wait for just the
# listener and (if present) the sampler before measuring allocator state.
checkpoint() {
    local pid=$1 expected=1 i threads from held
    [ -z "$observer" ] || expected=2
    for ((i=0; i<100; ++i)); do
        threads=$(awk '/^Threads:/{print $2}' "/proc/$pid/status") || return 1
        [ "$threads" = "$expected" ] && break
        sleep .05
    done
    [ "$threads" = "$expected" ] || return 1
    if [ -n "$observer" ]; then
        printf '?' >&7 && read -r -t 5 from heap held <&8 || return 1
        [ "$from" = "$pid" ] && [[ $heap =~ ^[1-9][0-9]*$ && $held =~ ^[1-9][0-9]*$ ]] || return 1
        # Allow up to one extra page for allocator rounding on the 16 KiB
        # control. Constant or out-of-order samples fail the instrument.
        (( held - heap >= 16384 && held - heap <= 20480 )) || return 1
    fi
    rss=$(awk '/^VmRSS:/{print $2}' "/proc/$pid/status") || return 1
    [[ $rss =~ ^[1-9][0-9]*$ ]]
}

# Drive a globbed batch and return the number of requests that answered 200.
# The count is load-bearing, not diagnostics: a batch that ends early (connection
# refused under the per-IP cap, dropped socket) silently shortens the interval a
# checkpoint bounds, and every number downstream becomes meaningless.
batch_200s() { # $1 = url with glob
    curl -s -o /dev/null -w '%{http_code}\n' "$1" 2>/dev/null | grep -c '^200$'
}

# IDENTITY CHECK: prove the responding server is the one this run started.
# ext_http binds with SO_REUSEPORT (ext_http.c:296), so a stale server from an
# earlier run can still hold the gate's port and SPLIT its traffic — and
# batch_200s still counts full batches, because the orphan answers the same
# routes with 200. Every measurement downstream is then silently wrong (this
# exact failure corrupted a measurement of this gate once: flat RSS over
# 20,000-request batches against a leaking server, because half the traffic
# went to a leak-free orphan). The route table carries a per-run nonce only
# this run's server can answer; probe it 20 times — traffic splitting is
# probabilistic, so a single lucky answer proves nothing. A stale server from
# an older gate run has the route but the WRONG nonce; anything else 404s.
NONCE="eigs-gate-$$-$RANDOM$RANDOM"
check_identity() { # $1 = label, $2 = port, $3 = server pid
    local i body
    for i in $(seq 1 20); do
        body=$(curl -s "http://127.0.0.1:$2/gate_nonce" 2>/dev/null)
        if [ "$body" != "$NONCE" ]; then
            kill "$3" 2>/dev/null || true
            wait "$3" 2>/dev/null || true
            fail "$1 INSTRUMENT: /gate_nonce answered '$body', not this run's nonce" \
                 "port $2 is shared (SO_REUSEPORT) with a stale listener — kill it and re-run; any measurement would be split and meaningless"
            return 1
        fi
    done
    return 0
}

# THREE consecutive measured batches, and the verdict is their MEDIAN (#768).
#
# A single warmup-then-measure is only valid if the warmup actually reached
# steady state, and it cannot tell whether it did. When it doesn't, B-A
# re-absorbs the one-time live allocations of startup (arena warmup, ~1.4 MB
# when #731 was measured) and reports them as a leak — forcing WARMUP=5 on a
# leak-free binary reproduces CI's exact figures to within ~1% on both checks
# (RSS1 2880 kB/1474 B-per-req vs 2852/1460; RSS2 1532/784 vs 1516/776).
# Whether the warmup was *truncated* or merely *too short for this machine*
# produces the identical signature, so counting requests is not enough:
# WARMUP=5 completes 5/5 and is still wrong.
#
# The discriminator is physical rather than statistical: **one-off startup
# growth happens once, a per-request leak happens in every batch.** A leak of
# N bytes/req leaks the same N in every subsequent batch, forever.
#
# #765 implemented that as "judge the SECOND batch", on the assumption that the
# one-time cost is front-loaded and therefore already spent by then. It is not.
# Each connection is served by a fresh EigsState on its own thread
# (ext_http.c:~1400), and worker setup costs land when wall-clock scheduling
# overlaps two workers' lifetimes, not at a fixed request count: the classic
# case under the old RSS metric was glibc mmap'ing a second per-thread arena
# (~2.7 MB, once) — invisible to uordblks, since a fresh arena is FREE heap,
# but the live worker allocations that come with overlapping workers are not,
# and they land wherever the scheduler puts them: measured on the dev box the
# step lands at request 400, 500, 600 and 700 across four otherwise identical
# runs, and on a slower or contended CI runner it lands past 3000 — i.e.
# inside measured batch 2, which #765 made the verdict. That is exactly how
# run 30439602640 failed (2876 kB, "first batch 0 kB") while attempt 2 of the
# same commit passed, and it is not a leak: a soak of 24,000 requests grows 0
# kB after warmup, bounding any real per-request leak at <3 B/req, versus the
# 1472 B/req the gate reported.
#
# Note the fingerprint #765 could already have used: batch 1 was 0 kB. A leak
# of 1472 B/req cannot be absent from the immediately preceding identical
# batch. So take three batches and judge the median — one-off growth, wherever
# it lands, moves at most one of the three, while a real leak moves all three
# and the median with them. This does not loosen the threshold by a single
# byte. That matters: this is the only instrument that sees per-request leaks
# at all (LSan never runs in a signal-killed server), so a gate that cries
# wolf gets quietened, and then the class goes unwatched.

# Pick a listen port BELOW the kernel's ephemeral range (#760, ported from
# test_http_server.sh). The old `(RANDOM % 10000) + 51000/52000` windows sit
# INSIDE it (32768-60999 on Linux), and this section runs right after the HTTP
# readiness oracle, whose hundreds of client connections hold ephemeral ports
# from exactly that window — so the server could lose its bind to a client of
# the previous section ("RSS2 authed route did not come up (port 59754)").
pick_port() {
    local lo hi
    lo=$(awk '{print $1}' /proc/sys/net/ipv4/ip_local_port_range 2>/dev/null)
    case "$lo" in ''|*[!0-9]*) lo=32768 ;; esac
    hi=$((lo - 1))
    lo=$((hi - 11999))
    [ "$lo" -lt 1024 ] && lo=1024
    echo $(( (RANDOM % (hi - lo + 1)) + lo ))
}

# $1 = label, $2 = route path, $3 = server script, $4 = optional setup route
run_growth_check() {
    local label="$1" route="$2" body="$3" setup=${4:-}
    local port srv_file="$scratch/server.eigs" srv_pid tries=0
    local i n count rss heap reason rc=0 detail
    local -a h r
    port=$(pick_port)
    printf '%s\n' "$body" | sed -e "s/__PORT__/$port/" -e "s/__NONCE__/$NONCE/" > "$srv_file" || exit 1

    LD_PRELOAD="${observer:+$observer:}${LD_PRELOAD:-}" "$EIGS" "$srv_file" > "$scratch/server.log" 2>&1 &
    srv_pid=$!
    until curl -fsS -o /dev/null "http://127.0.0.1:$port${setup:-$route}" 2>/dev/null; do
        tries=$((tries + 1))
        if [ "$tries" -gt 100 ] || ! kill -0 "$srv_pid" 2>/dev/null; then
            fail "$label server never came up" "port $port"
            tail -10 "$scratch/server.log"
            kill "$srv_pid" 2>/dev/null || true
            wait "$srv_pid" 2>/dev/null || true
            return
        fi
        sleep 0.1
    done
    check_identity "$label" "$port" "$srv_pid" || return

    if [ -n "$setup" ] && ! {
        curl -fsS "http://127.0.0.1:$port$setup" | grep -q "ok" &&
        curl -fsS "http://127.0.0.1:$port$route" | grep -q "top secret"
    }; then
        fail "$label auth setup"
        rc=1
    else
        for i in 0 1 2 3; do
            n=$MEASURE
            [ "$i" -ne 0 ] || n=$WARMUP
            count=$(batch_200s "http://127.0.0.1:$port$route?[1-$n]")
            if [ "$count" != "$n" ]; then
                fail "$label INSTRUMENT: batch $i incomplete" "$count/$n responses"
                rc=1
                break
            fi
            if ! checkpoint "$srv_pid"; then
                fail "$label INSTRUMENT: invalid or missing measurement after batch $i" "pid $srv_pid"
                rc=1
                break
            fi
            r[i]=$rss
            if [ -n "$observer" ]; then h[i]=$heap; fi
        done
    fi
    kill "$srv_pid" 2>/dev/null || true
    wait "$srv_pid" 2>/dev/null || true
    [ "$rc" -eq 0 ] || return

    detail="warmup=$WARMUP batches=3x$MEASURE"
    if [ -n "$observer" ]; then
        reason=$(leak_verdict "$THRESHOLD_KB" "$(( (h[1] - h[0]) / 1024 ))" \
            "$(( (h[2] - h[1]) / 1024 ))" "$(( (h[3] - h[2]) / 1024 ))") || rc=1
        detail="$detail heap_bytes=[${h[*]}] heap: $reason"
    fi
    reason=$(leak_verdict "$RSS_THRESHOLD_KB" "$((r[1]-r[0]))" "$((r[2]-r[1]))" "$((r[3]-r[2]))") || rc=1
    if [ "$rc" -eq 0 ]; then
        ok "$label $detail | rss: $reason"
    else
        fail "$label $detail | rss: $reason"
    fi
}

run_growth_check "RSS1 shared_incr" "/sinc" \
'r is http_route of ["GET", "/sinc", "code", "shared_incr of [\"counter\", 1]"]
n is http_route of ["GET", "/gate_nonce", "code", "\"__NONCE__\""]
s is http_serve of [__PORT__]'

# require_auth is seeded as a source string that evaluates to "" (= allow), so
# every /secret request takes the shared-store auth branch at
# the shared_find(srv, "require_auth") lookup.
run_growth_check "RSS2 authed route" "/secret" \
'a is http_route of ["GET", "/asetup", "code", "shared_set of [\"require_auth\", \"\\\"\\\"\"]\n\"ok\""]
s2 is http_route_authed of ["GET", "/secret", "code", "\"top secret\""]
n is http_route of ["GET", "/gate_nonce", "code", "\"__NONCE__\""]
s is http_serve of [__PORT__]' /asetup

# #2351: the response state a route sets with http_respond is allocated and freed
# for each request. Keep this row sensitive even with only RSS available.
# RSS alone needs over 4096 KiB per 2000 requests, or 2,098 bytes each. The route
# therefore repeats every allocation 1,000 times: 1,000 names and values set,
# all 1,000 set again (each value replaced), 1,000 cookies, and a third call that
# is refused at its last item, after its names have been sorted. The smallest
# allocation is 4 bytes for each entry of an array, so the smallest thing that
# can be left unfreed is at least 4,000 bytes for each request. Status 200
# also pins batch completion.
run_growth_check "RSS3 http_respond" "/respond" \
'r is http_route of ["GET", "/respond", "code", "h is {}\nc is []\ni is 0\nloop while i < 1000:\n    h[\"h\" + (str of i)] is \"v\"\n    append of [c, \"c\" + (str of i) + \"=1\"]\n    i is i + 1\nhttp_respond of {\"status\": 200, \"headers\": h, \"cookies\": c}\nhttp_respond of {\"headers\": h}\ncaught is false\ntry:\n    http_respond of {\"headers\": h, \"cookies\": [\"refused \"]}\ncatch e:\n    caught is true\nassert of [caught, \"the third call must be refused\"]\n\"ok\""]
n is http_route of ["GET", "/gate_nonce", "code", "\"__NONCE__\""]
s is http_serve of __PORT__'


if [ -n "$observer" ]; then exec 7>&- 8>&-; fi

# #2373 uses raw Python sockets and pick_port; minimum allocation per request
# is 128 * 64 = 8192 bytes (list slots), above twice 4096 KiB / 2000.
# The check is row QH17-leak of tests/test_http_request_header.py. This file
# prints one PASS: or FAIL: line for each check and the suite counts those
# lines, so the verdict line of the row is not printed beside the line of
# RSS4: a failing RSS4 carries it, without the colon after its first word.
QH_RSS=$(python3 "$TESTS_DIR/test_http_request_header.py" --row QH17-leak 2>&1)
QH_RSS_RC=$?
QH_RSS_SAID=$(grep -E '^(PASS|FAIL|SKIP): ' <<< "$QH_RSS")
QH_RSS_SAID=${QH_RSS_SAID/: / }
grep -vE '^(PASS|FAIL|SKIP): ' <<< "$QH_RSS"
if [ "$QH_RSS_RC" -eq 0 ] && grep -qxF 'HTTP_REQUEST_HEADER: 1 passed, 0 failed, 0 skipped' <<< "$QH_RSS"; then
    ok "RSS4 http_request_header"
else
    fail "RSS4 http_request_header" "rc=$QH_RSS_RC; the row said: ${QH_RSS_SAID:-no verdict line}"
fi

# #2375: the raw-peer rows size their work from the outbound allocation
# census. Keep one verdict line here: the child row's marker is shown without
# a colon only when this wrapper reports a failure (as RSS4 does above).
for HF_RSS_ROW in leak-success leak-error; do
    HF_RSS=$(python3 "$TESTS_DIR/test_http_fetch.py" --leak --row "^$HF_RSS_ROW$" 2>&1)
    HF_RSS_RC=$?
    HF_RSS_SAID=$(grep -E '^[[:space:]]*(PASS|FAIL|SKIP): ' <<< "$HF_RSS")
    HF_RSS_SAID=${HF_RSS_SAID/: / }
    grep -vE '^[[:space:]]*(PASS|FAIL|SKIP): ' <<< "$HF_RSS"
    if [ "$HF_RSS_RC" -eq 0 ] && grep -qxF 'HTTP_FETCH: 1 passed, 0 failed, 0 skipped' <<< "$HF_RSS"; then
        ok "RSS http_fetch $HF_RSS_ROW"
    elif [ "$HF_RSS_RC" -eq 0 ] && grep -qxF 'HTTP_FETCH: 0 passed, 0 failed, 1 skipped' <<< "$HF_RSS"; then
        echo "  SKIP: RSS http_fetch $HF_RSS_ROW: ${HF_RSS_SAID:-unavailable on this build}"
    else
        fail "RSS http_fetch $HF_RSS_ROW" "rc=$HF_RSS_RC; the row said: ${HF_RSS_SAID:-no verdict line}"
    fi
done
unset HF_RSS_ROW HF_RSS HF_RSS_RC HF_RSS_SAID

# RSS5 (#2370): the door's read path. Counting each batch's requests from 0,
# request i is the refused named row i/2 of #2370 when i is even, a chunked
# request of 2,000 bytes when i leaves 1 on division by 4, and one of 60,000
# bytes when it leaves 3 (bodies in chunks of 8 bytes); 1,000 to warm up, three
# batches of 2,000, the median of the three against 4,096 kB. The check is row
# D14-leak of tests/test_http_door.py (raw sockets: the refused rows hold bytes
# curl does not send). RSS5 uses one glibc arena to reduce RSS swings (#2414).
# Its verdict line is carried as RSS4's is.
DOOR_RSS=$(python3 "$TESTS_DIR/test_http_door.py" --row D14-leak 2>&1)
DOOR_RSS_RC=$?
DOOR_RSS_SAID=$(grep -E '^(PASS|FAIL|SKIP): ' <<< "$DOOR_RSS")
DOOR_RSS_SAID=${DOOR_RSS_SAID/: / }
grep -vE '^(PASS|FAIL|SKIP): ' <<< "$DOOR_RSS"
if [ "$DOOR_RSS_RC" -eq 0 ] && grep -qxF 'HTTP_DOOR: 1 passed, 0 failed, 0 skipped' <<< "$DOOR_RSS"; then
    ok "RSS5 llhttp door"
else
    fail "RSS5 llhttp door" "rc=$DOOR_RSS_RC; the row said: ${DOOR_RSS_SAID:-no verdict line}"
fi

echo "HTTP_RSS: $PASS passed, $FAIL failed"
[ "$FAIL" -eq 0 ]
