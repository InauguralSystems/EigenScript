#!/bin/bash
# The server suite owns the section inventory. Linux measures RSS through
# /proc in 45c, which shares a planner chunk with 44 and still reports a skip.
set -euo pipefail
log=$(mktemp)
trap 'rm -f "$log"' EXIT
sections=$(sed -nE 's/^echo "\[(44|45[a-z0-9]*)(\/[0-9]+)?\] .*/\1/p' \
    tests/run_all_tests.sh tests/sections/*.sh | grep -vx 45c | tr '\n' ' ')
export EIGS_SUITE_SECTIONS="$sections"
bash tests/run_all_tests.sh 2>&1 | tee "$log"
grep -E '^HTTP_FETCH_LIBCURL: libcurl/[0-9]' "$log"
# 45l relays child rows. On macOS allow each missing facility once, while
# still requiring the test-hooks binary and the HTTP peer.
no_proc=0
no_valgrind=0
if [[ $(uname -s) == Darwin ]]; then
    test -r /proc/self/environ || no_proc=1
    command -v valgrind >/dev/null || no_valgrind=1
fi
awk -v no_proc="$no_proc" -v no_valgrind="$no_valgrind" '
    BEGIN {
        n = split(ENVIRON["EIGS_SUITE_SECTIONS"], ids, " ")
        optional["  SKIP: /proc environ read-back (no /proc on this platform)"] = no_proc
        optional["  SKIP: instruction counts require Cachegrind and a non-ASan binary"] = no_valgrind
    }
    /^\[[0-9a-z]+(\/[0-9]+)?\] / {
        id = $1
        sub(/^\[/, "", id)
        sub(/(\/.*|\])$/, "", id)
    }
    /^  PASS: / && !/^  PASS: all 0 / { count[id]++ }
    # 45i and 45j relay child rows verbatim. Their parent checks the exact
    # platform-specific count, including loader and procfs omissions.
    /^  PASS: http_fetch contract$/ && id == "45i" { contract[id]++ }
    /^  PASS: llhttp door contract$/ && id == "45j" { contract[id]++ }
    /^  SKIP: / {
        skipped[id]++
        if (id == "45l" && optional[$0]) {
            accepted[id]++
            delete optional[$0]
        }
    }
    END {
        if (!n) exit 1
        for (i = 1; i <= n; i++) {
            id = ids[i]
            printf "[%s] %d passed, %d skipped\n", id, count[id], skipped[id]
            if (!count[id]) bad = 1
            if (id == "45i" || id == "45j") {
                if (contract[id] != 1) bad = 1
            } else if (skipped[id] != accepted[id]) bad = 1
        }
        exit bad
    }
' "$log"
