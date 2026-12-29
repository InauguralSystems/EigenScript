#!/bin/bash
# #3112: keys chosen to collide under the old unseeded FNV-1a must not slow a
# table down. tests/fnv_collide.c builds 20,000 distinct keys with one 32-bit
# FNV-1a hash, and 20,000 random keys of the same shape. Each table that a
# runtime string can reach is filled with both sets; the colliding set must
# take under 3x the random set (best of five runs each, interleaved; a
# loaded box shows a bimodal 35 or 70 ms for the same run, which a best of
# three could still pair badly).
#
#   dict    d[k] is v                     (dict_probe_hash)
#   json    json_decode of an object      (dict_probe_hash, decoder path)
#   module  mod[k] is v on a namespace    (env_hash_name, module env table)
#   http    http_fetch response headers   (ext_http header grouping), only in
#           an HTTP build. The 64 KiB header cap allows about 3,900 names, so
#           this row uses 3,900 keys rather than 20,000.
#
# Compile-time tables (#3143): `eval` and `sandbox_run` compile text the
# program supplies, so 20,000 separate statements reach the constant pool's
# dedup index and the compiler's name sets. These rows allow under 5x.
#
#   eval int     eval of "a is <n> + 0" lines   (const_hash_value, integers;
#                the keys invert the old unkeyed 64-bit mix)
#   sandbox int  sandbox_run of the same source (the same index, sandbox path)
#   eval name    eval of "<name> is 0" lines    (name_set_hash)
#   eval string  eval of "a is \"<key>\"" lines (const_hash_value, strings)
#
# Also: with the EIGS_TEST_HOOKS CLI, an entropy failure during script startup exits 1 with a
# message instead of calling abort().
#
# Restoring the unseeded hash on any of these paths makes its row take
# tens to hundreds of times longer (quadratic insertion), far past its limit.
set -u
TESTS_DIR="$(cd "$(dirname "$0")" && pwd)"
SRC_DIR="$(cd "$TESTS_DIR/.." && pwd)/src"
EIGS="${EIGS:-$SRC_DIR/eigenscript}"
CC="${CC:-cc}"
WERROR_FLAGS_FILE="$TESTS_DIR/../tools/werror_flags.txt"
. "$TESTS_DIR/../tools/read_werror_flags.sh" || exit 1
PASS=0
FAIL=0
ok()   { echo "  PASS: $1"; PASS=$((PASS + 1)); }
fail() { echo "  FAIL: $1${2:+ ($2)}"; FAIL=$((FAIL + 1)); }
finish() { echo "HASH_FLOOD: $PASS passed, $FAIL failed"; [ "$FAIL" = 0 ]; exit $?; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs_hash_flood.XXXXXX")
SERVER_PID=
cleanup() {
    if [ -n "$SERVER_PID" ]; then kill "$SERVER_PID" 2>/dev/null; wait "$SERVER_PID" 2>/dev/null; fi
    rm -rf "$WORK"
}
trap cleanup EXIT
unset EIGS_HASH_KEY EIGS_REPLAY EIGS_TRACE

# Read the patched header only after normal shutdown. A fixed constant
# independent of the supplied value must not pass the measurement test.
. "$TESTS_DIR/lsan_classify.sh" || exit 1
fixture="$TESTS_DIR/test_dict.eigs"
fixed=0123456789abcdef0011223344556677
record_key() {
    local result status
    result=$(EIGS_TRACE="$WORK/key.tape" "$EIGS" "$fixture" 2>&1); status=$?
    [ "$(lsan_classify_name "$result")" = none ] && [ "$status" = 0 ] || return 1
    awk 'NR == 1 && $1 == "V" {print $4}' "$WORK/key.tape"
}
if first=$(record_key) && second=$(record_key) &&
   [[ $first =~ ^[0-9a-f]{32}$ && $second =~ ^[0-9a-f]{32}$ && $first != "$second" ]]; then
    ok "unset runs draw distinct process keys"
else
    fail "unset process keys"
fi
if actual=$(EIGS_HASH_KEY="$fixed" record_key) && [ "$actual" = "$fixed" ]; then
    ok "record the requested process key"
else
    fail "fixed process key"
fi
for invalid in '' abc "${fixed}0" "${fixed%?}g"; do
    EIGS_HASH_KEY="$invalid" "$EIGS" "$fixture" >"$WORK/out" 2>"$WORK/err"; rc=$?
    # This standalone child rejects every sanitizer report, including leaks.
    diagnostic=$(cat "$WORK/err")
    if [ "$(lsan_classify_name "$diagnostic")" = none ] && [ "$rc" = 1 ] &&
       [ ! -s "$WORK/out" ] && [ "$diagnostic" = "EIGS_HASH_KEY: expected exactly 32 lowercase hexadecimal digits" ]; then
        ok "reject malformed hash key before execution"
    else
        fail "malformed hash key" "rc=$rc $diagnostic"
    fi
done

# #3183: a pin is consumed by the CLI. The script cannot read it, a traced
# script's tape body never carries it, and a child draws its own key.
printf 'print of (env_get of "EIGS_HASH_KEY")\n' > "$WORK/read_key.eigs"
seen=$(EIGS_HASH_KEY="$fixed" EIGS_TRACE="$WORK/read_key.tape" "$EIGS" "$WORK/read_key.eigs" 2>&1); seen_rc=$?
if [ "$(lsan_classify_name "$seen")" = none ] && [ "$seen_rc" = 0 ] && [ "$seen" = null ] &&
   [ -s "$WORK/read_key.tape" ] && ! awk 'NR > 1' "$WORK/read_key.tape" | grep -qF "$fixed"; then
    ok "pinned key is not visible to the script or its tape"
else
    fail "pinned key visible to the script" "rc=$seen_rc $seen"
fi
# unsetenv alone leaves the original bytes in the process's starting
# environment, which a child can read back through /proc/<ppid>/environ.
if [ -r /proc/self/environ ]; then
    printf 'r is exec_capture of ["sh", "-c", "tr \\"\\\\0\\" \\"\\\\n\\" < /proc/$PPID/environ"]\nprint of (r[1])\nexit of (r[0])\n' > "$WORK/proc_env.eigs"
    procenv=$(EIGS_HASH_KEY="$fixed" "$EIGS" "$WORK/proc_env.eigs" 2>&1); procenv_rc=$?
    if [ "$(lsan_classify_name "$procenv")" = none ] && [ "$procenv_rc" = 0 ] &&
       printf '%s' "$procenv" | grep -q '^PATH=' && ! printf '%s' "$procenv" | grep -qF "$fixed"; then
        ok "pinned key is not readable from the parent's /proc environ"
    else
        fail "pinned key readable from /proc environ" "rc=$procenv_rc"
    fi

    # #3198: use execve to pass duplicate names through to the CLI.
    # A similarly named entry between the pins must survive unchanged.
    cat > "$WORK/duplicate_pin.c" <<'EOF'
#include <unistd.h>
int main(int argc, char **argv) {
    char *envp[] = {
        "EIGS_HASH_KEY=0123456789abcdef0011223344556677",
        "EIGS_HASH_KEY_EXTRA=kept",
        "EIGS_HASH_KEY=fedcba9876543210fedcba9876543210",
        "PATH=/usr/bin:/bin",
        NULL
    };
    if (argc != 3) return 1;
    execve(argv[1], argv + 1, envp);
    return 127;
}
EOF
    # shellcheck disable=SC2086  # WERROR_FLAGS is a flag list
    if ! "$CC" $WERROR_FLAGS -o "$WORK/duplicate_pin" "$WORK/duplicate_pin.c" 2> "$WORK/cc.err"; then
        fail "build duplicate_pin" "$(cat "$WORK/cc.err")"
        finish
    fi
    # execve needs a path even if EIGS is a bare command name.
    cli=$(command -v -- "$EIGS") || { fail "locate CLI"; finish; }
    procenv=$("$WORK/duplicate_pin" "$cli" "$WORK/proc_env.eigs" 2>&1); procenv_rc=$?
    cleared=EIGS_HASH_KEY=00000000000000000000000000000000
    expected=$(printf '%s\n' "$cleared" EIGS_HASH_KEY_EXTRA=kept "$cleared" PATH=/usr/bin:/bin)
    if [ "$(lsan_classify_name "$procenv")" = none ] && [ "$procenv_rc" = 0 ] &&
       [ "$procenv" = "$expected" ]; then
        ok "CLI overwrites both copies of a duplicate hash pin"
    else
        fail "duplicate hash pin cleanup" "rc=$procenv_rc"
    fi
else
    echo "  SKIP: /proc environ read-back (no /proc on this platform)"
fi
child_keys=
for trial in 1 2; do
    printf 'r is exec_capture of ["env", "EIGS_TRACE=%s", "%s", "%s"]\nprint of (r[0])\n' \
        "$WORK/child$trial.tape" "$EIGS" "$fixture" > "$WORK/spawn.eigs"
    spawned=$(EIGS_HASH_KEY="$fixed" "$EIGS" "$WORK/spawn.eigs" 2>&1); spawned_rc=$?
    [ "$(lsan_classify_name "$spawned")" = none ] && [ "$spawned_rc" = 0 ] && [ "$spawned" = 0 ] || child_keys=bad
    child_keys="$child_keys $(awk 'NR == 1 && $1 == "V" {print $4}' "$WORK/child$trial.tape")"
done
read -r k1 k2 extra <<< "$child_keys"
if [[ $k1 =~ ^[0-9a-f]{32}$ && $k2 =~ ^[0-9a-f]{32}$ && -z $extra &&
      $k1 != "$fixed" && $k2 != "$fixed" && $k1 != "$k2" ]]; then
    ok "child of a pinned process draws a fresh key"
else
    fail "child inherits the pinned key" "$child_keys"
fi

# ASan reserves shadow memory incompatible with Valgrind.
if command -v valgrind >/dev/null && ! grep -aq __asan_init "$EIGS"; then
    equal_ir() {
        local trial count previous=
        for trial in 1 2 3 4 5; do
            valgrind --tool=cachegrind --cache-sim=no --log-file="$WORK/log" \
                --cachegrind-out-file="$WORK/cg" "$EIGS" "$fixture" >/dev/null || return 1
            count=$(awk '$1 == "summary:" {print $2}' "$WORK/cg")
            [[ $count =~ ^[1-9][0-9]*$ && ( -z $previous || $previous == "$count" ) ]] || return 1
            previous=$count
        done
    }
    if EIGS_HASH_KEY="$fixed" equal_ir; then ok "fixed key Ir"; else fail "fixed key Ir"; fi
    if EIGS_REPLAY="$WORK/key.tape" equal_ir; then ok "replay Ir"; else fail "replay Ir"; fi
else
    echo "  SKIP: instruction counts require Cachegrind and a non-ASan binary"
fi

# shellcheck disable=SC2086  # WERROR_FLAGS is a flag list
if ! "$CC" ${WERROR_FLAGS:-} -O2 -o "$WORK/fnv_collide" "$TESTS_DIR/fnv_collide.c" 2> "$WORK/cc.err"; then
    fail "build fnv_collide" "$(cat "$WORK/cc.err")"
    finish
fi
if ! "$WORK/fnv_collide" 20000 > "$WORK/collide.txt" || ! "$WORK/fnv_collide" 20000 random > "$WORK/random.txt" ||
   ! "$WORK/fnv_collide" 20000 int > "$WORK/int_collide.txt" || ! "$WORK/fnv_collide" 20000 intrandom > "$WORK/int_random.txt"; then
    fail "generate keys"
    finish
fi
# The generator checks each key's old hash itself; also check that the sets
# are what the rows assume: 20,000 distinct keys each.
for set in collide random int_collide int_random; do
    n=$(sort -u "$WORK/$set.txt" | wc -l | tr -d ' ')
    if [ "$n" = 20000 ]; then ok "20000 distinct $set keys"; else fail "$set key count" "$n"; fi
done

printf 'x is 1\n' > "$WORK/flood_mod.eigs"
cat > "$WORK/flood.eigs" <<'EOF'
import flood_mod
text is read_text of [env_get of "FLOOD_KEYS", 100000000]
ks is split of [text, "\n"]
n is (len of ks) - 1
mode is env_get of "FLOOD_MODE"
if mode == "json":
    parts is []
    i is 0
    loop while i < n:
        append of [parts, "\"" + ks[i] + "\":" + (str of i)]
        i is i + 1
    doc is "{" + (join of [parts, ","]) + "}"
    t0 is monotonic_ms of null
    table is json_decode of doc
    t1 is monotonic_ms of null
if mode == "dict":
    table is {}
    t0 is monotonic_ms of null
    i is 0
    loop while i < n:
        table[ks[i]] is i
        i is i + 1
    t1 is monotonic_ms of null
if mode == "module":
    t0 is monotonic_ms of null
    i is 0
    loop while i < n:
        flood_mod[ks[i]] is i
        i is i + 1
    t1 is monotonic_ms of null
    table is flood_mod
if mode == "evalint" or mode == "sandboxint" or mode == "evalname" or mode == "evalstring":
    # One statement per key, then the last binding as the program's value.
    parts is []
    i is 0
    loop while i < n:
        if mode == "evalname":
            append of [parts, ks[i] + " is 0"]
        else:
            if mode == "evalstring":
                append of [parts, "a is \"" + ks[i] + "\""]
            else:
                append of [parts, "a is " + ks[i] + " + 0"]
        i is i + 1
    want is ks[n - 1]
    if mode == "evalname":
        append of [parts, ks[n - 1]]
        want is "0"
    else:
        append of [parts, "a"]
    src is join of [parts, "\n"]
    t0 is monotonic_ms of null
    if mode == "sandboxint":
        answer is sandbox_run of [src]
    else:
        answer is eval of src
    t1 is monotonic_ms of null
    if mode == "sandboxint":
        if answer["ok"] != true:
            print of f"sandbox_run failed: {answer}"
            exit of 1
        answer is answer["result"]
    if (str of answer) != want:
        print of f"wrong value: {answer} want {want}"
        exit of 1
    table is null
    count is len of parts
if mode == "http":
    t0 is monotonic_ms of null
    answer is http_fetch of {"url": env_get of "FLOOD_URL"}
    t1 is monotonic_ms of null
    table is answer["headers"]
if table != null:
    count is len of (keys of table)
print of f"{count} {t1 - t0}"
EOF

# run_mode MODE KEYS -> "count ms" from one run; status nonzero on error.
run_mode() {
    FLOOD_MODE=$1 FLOOD_KEYS=$2 "$EIGS" "$WORK/flood.eigs" 2>&1
}

# check_row LABEL MODE WANT_COUNT RANDOM_KEYS COLLIDE_KEYS [LIMIT]
# LIMIT is the allowed ratio of colliding to random time (default 3).
check_row() {
    local label=$1 mode=$2 want=$3 rkeys=$4 ckeys=$5 limit=${6:-3}
    local best_r= best_c= out rc count ms trial which keys
    for trial in 1 2 3 4 5; do
        for which in r c; do
            if [ "$which" = r ]; then keys=$rkeys; else keys=$ckeys; fi
            out=$(run_mode "$mode" "$keys"); rc=$?
            count=${out%% *}; ms=${out#* }
            if [ "$rc" != 0 ] || [ "$count" != "$want" ]; then
                fail "$label run" "rc=$rc want $want keys, got: $out"
                return
            fi
            if [ "$which" = r ]; then
                best_r=$(awk -v a="${best_r:-$ms}" -v b="$ms" 'BEGIN { print (b < a ? b : a) }')
            else
                best_c=$(awk -v a="${best_c:-$ms}" -v b="$ms" 'BEGIN { print (b < a ? b : a) }')
            fi
        done
    done
    if awk -v r="$best_r" -v c="$best_c" -v l="$limit" 'BEGIN { exit !(c < l * r) }'; then
        ok "$label: colliding keys ${best_c} ms vs random ${best_r} ms (under ${limit}x)"
    else
        fail "$label: colliding keys ${best_c} ms vs random ${best_r} ms (${limit}x or more)"
    fi
}

check_row "dict 20000 keys" dict 20000 "$WORK/random.txt" "$WORK/collide.txt"
check_row "json object 20000 keys" json 20000 "$WORK/random.txt" "$WORK/collide.txt"
# The module namespace also holds its own binding x.
check_row "module namespace 20000 keys" module 20001 "$WORK/random.txt" "$WORK/collide.txt"
# Compile-time tables (#3143). The count is the statements plus the last line.
check_row "eval 20000 integer constants" evalint 20001 "$WORK/int_random.txt" "$WORK/int_collide.txt" 5
check_row "sandbox_run 20000 integer constants" sandboxint 20001 "$WORK/int_random.txt" "$WORK/int_collide.txt" 5
check_row "eval 20000 names" evalname 20001 "$WORK/random.txt" "$WORK/collide.txt" 5
check_row "eval 20000 string constants" evalstring 20001 "$WORK/random.txt" "$WORK/collide.txt" 5

# The entropy-failure seam exists only in the make-built EIGS_TEST_HOOKS CLI
# (tests/fsync_test_hook.c): script startup must fail with a message and exit 1,
# not abort (SIGABRT would be 134).
HOOK_EIGS="${HOOK_EIGS:-$SRC_DIR/../build/test/eigenscript_fsync_hooks}"
if [ -x "$HOOK_EIGS" ]; then
    for flag in --version -v --help -h --build-info; do
        if expected=$("$HOOK_EIGS" "$flag" 2>&1) && [ -n "$expected" ] &&
           actual=$(EIGS_TEST_ENTROPY=fail "$HOOK_EIGS" "$flag" 2>&1) && [ "$actual" = "$expected" ]; then
            ok "$flag works without entropy"
        else
            fail "$flag without entropy" "expected successful, unchanged output"
        fi
    done
    printf 'print of "ran"\n' > "$WORK/ran.eigs"
    ENT_OUT=$(EIGS_TEST_ENTROPY=fail "$HOOK_EIGS" "$WORK/ran.eigs" 2>&1); ENT_RC=$?
    if [ "$ENT_RC" = 1 ] && grep -q 'cannot initialize hashing' <<< "$ENT_OUT" && ! grep -qx ran <<< "$ENT_OUT"; then
        ok "entropy failure: the CLI exits 1 with a message instead of aborting"
    else
        fail "entropy failure exit" "rc=$ENT_RC out=$ENT_OUT"
    fi
    ENT_OUT=$("$HOOK_EIGS" "$WORK/ran.eigs" 2>&1); ENT_RC=$?
    if [ "$ENT_RC" = 0 ] && [ "$ENT_OUT" = ran ]; then
        ok "entropy seam control: the hook binary runs without EIGS_TEST_ENTROPY"
    else
        fail "entropy seam control" "rc=$ENT_RC out=$ENT_OUT"
    fi
else
    echo "  SKIP: entropy failure exit (needs the make-built EIGS_TEST_HOOKS binary)"
fi

# HTTP rows run only where http_fetch exists and a local peer can start.
printf 'try:\n    http_fetch of null\ncatch problem:\n    print of problem.message\n' > "$WORK/probe.eigs"
PROBE=$("$EIGS" "$WORK/probe.eigs" 2>&1); PROBE_RC=$?
if [ "$PROBE_RC" != 0 ] || grep -Eq 'undefined variable|capability unavailable' <<< "$PROBE"; then
    echo "  SKIP: http header grouping (binary built without HTTP)"
elif ! command -v python3 > /dev/null 2>&1; then
    echo "  SKIP: http header grouping (no python3 for the local peer)"
else
    head -3900 "$WORK/random.txt" > "$WORK/hr.txt"
    head -3900 "$WORK/collide.txt" > "$WORK/hc.txt"
    # Serve each key file's names as response header names, one connection
    # at a time, on an ephemeral port printed first.
    cat > "$WORK/peer.py" <<'EOF'
import socket, sys
names = {p: open(p, 'rb').read().split() for p in sys.argv[1:]}
srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
srv.bind(('127.0.0.1', 0)); srv.listen(8)
print(srv.getsockname()[1], flush=True)
while True:
    conn, _ = srv.accept()
    req = b''
    while b'\r\n\r\n' not in req:
        chunk = conn.recv(65536)
        if not chunk: break
        req += chunk
    path = req.split(b' ', 2)[1].decode() if req.count(b' ') >= 2 else '/'
    keys = names.get(path, [])
    head = b'HTTP/1.1 200 OK\r\n' + b''.join(k + b': 1\r\n' for k in keys)
    conn.sendall(head + b'Content-Length: 0\r\nConnection: close\r\n\r\n')
    conn.close()
EOF
    python3 "$WORK/peer.py" "$WORK/hr.txt" "$WORK/hc.txt" > "$WORK/port" 2> "$WORK/peer.err" &
    SERVER_PID=$!
    for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        [ -s "$WORK/port" ] && break
        sleep 0.25
    done
    PORT=$(head -1 "$WORK/port")
    if [ -z "$PORT" ]; then
        fail "http peer start" "$(cat "$WORK/peer.err")"
    else
        # The URL path selects the key file; the keys file argument only
        # labels the run, so pass the URL per set through check_row's KEYS.
        http_row() {
            local best_r= best_c= out rc count ms trial which
            for trial in 1 2 3 4 5; do
                for which in hr hc; do
                    out=$(FLOOD_MODE=http FLOOD_KEYS="$WORK/$which.txt" \
                          FLOOD_URL="http://127.0.0.1:$PORT$WORK/$which.txt" "$EIGS" "$WORK/flood.eigs" 2>&1); rc=$?
                    count=${out%% *}; ms=${out#* }
                    # Content-Length and Connection join the 3,900 names.
                    if [ "$rc" != 0 ] || [ "$count" != 3902 ]; then
                        fail "http header grouping run" "rc=$rc want 3902 headers, got: $out"
                        return
                    fi
                    if [ "$which" = hr ]; then
                        best_r=$(awk -v a="${best_r:-$ms}" -v b="$ms" 'BEGIN { print (b < a ? b : a) }')
                    else
                        best_c=$(awk -v a="${best_c:-$ms}" -v b="$ms" 'BEGIN { print (b < a ? b : a) }')
                    fi
                done
            done
            if awk -v r="$best_r" -v c="$best_c" 'BEGIN { exit !(c < 3 * r) }'; then
                ok "http header grouping 3900 names: colliding ${best_c} ms vs random ${best_r} ms (under 3x)"
            else
                fail "http header grouping 3900 names: colliding ${best_c} ms vs random ${best_r} ms (3x or more)"
            fi
        }
        http_row
    fi
fi
finish
