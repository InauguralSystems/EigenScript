#!/usr/bin/env bash
# What a sandbox run shares with its host, using the owning variant: host
# functions that it calls (tests/test_sandbox_host.c), and files that its text
# names.
set -euo pipefail
# With the observer on, the compiler looks no module up. A tape changes both.
unset EIGS_OBS_FORCE EIGS_TRACE EIGS_REPLAY EIGS_REPLAY_STRICT
ROOT=$(cd "$(dirname "$0")/.." && pwd)
variant=
for candidate in "$ROOT"/build/*/eigenscript; do
    if [[ "$ROOT/src/eigenscript" -ef "$candidate" ]]; then
        variant=$(basename "$(dirname "$candidate")")
        break
    fi
done
if [[ -z "$variant" ]]; then
    variant=release
    echo "sandbox host: build.sh layout; separately built release-object check"
fi
make --no-print-directory -C "$ROOT" sandbox-host-test "SANDBOX_HOST_VARIANT=$variant"
host_tmo() {
    if command -v timeout >/dev/null 2>&1; then timeout 120 "$@"
    elif command -v gtimeout >/dev/null 2>&1; then gtimeout 120 "$@"
    else "$@"
    fi
}
d=$(mktemp -d)
trap 'rm -rf "$d"' EXIT
source "$ROOT/tests/lsan_classify.sh"

rc=0
(cd "$d" && host_tmo "$ROOT/build/$variant/test_sandbox_host" > "$d/out" 2>&1) || rc=$?
cat "$d/out"
classification=0
lsan_classify "$(cat "$d/out")" || classification=$?
[[ "$rc" -eq 0 && "$classification" -eq 2 ]] || exit 1
[[ $(grep -Fxc 'sandbox host: 36 checks, 0 failed' "$d/out") -eq 1 ]] || exit 1

# check_peak LABEL PROGRAM OUTPUT BYTES: it prints OUTPUT and never holds BYTES.
check_peak() {
    rc=0
    (cd "$d" && EIGS_ALLOC_STATS=1 host_tmo "$ROOT/src/eigenscript" "$2" > "$d/out" 2> "$d/err") || rc=$?
    classification=0
    lsan_classify "$(cat "$d/out" "$d/err")" || classification=$?
    peak=$(sed -n 's/^eigs-alloc-stats: .* peak=\([0-9]*\) .*/\1/p' "$d/err")
    if [[ "$rc" -eq 0 && "$classification" -eq 2 && "$(cat "$d/out")" == "$3" &&
          -n "$peak" && "$peak" -lt "$4" ]]; then
        echo "PASS: $1 (peak=$peak)"
    else
        echo "FAIL: $1 (rc=$rc peak=${peak:-none})"
        cat "$d/out" "$d/err"
        exit 1
    fi
}

# The file is there, and large: a run that reads it shows in the peak.
awk 'BEGIN { for (i = 0; i < 40000; i++) print "large_" i " is " i }' > "$d/large.eigs"
cat > "$d/names.eigs" <<'EOF'
r is sandbox_run of "define f() as:\n    load_file of \"large.eigs\"\n1 + 1\n"
print of r.result
EOF
check_peak "text that names a file does not read it" names.eigs 2 "$(wc -c < "$d/large.eigs")"

# A run that defines a function stays until a collection, with its names.
cat > "$d/runs.eigs" <<'EOF'
for i in range of 200:
    r is sandbox_run of "define f(x) as:\n    return x + 1\nf of 4\n"
print of r.result
EOF
check_peak "a finished run is small until a collection" runs.eigs 5 3000000
