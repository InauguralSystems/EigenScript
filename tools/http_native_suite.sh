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
awk '
    BEGIN { n = split(ENVIRON["EIGS_SUITE_SECTIONS"], ids, " ") }
    /^\[[0-9a-z]+(\/[0-9]+)?\] / {
        id = $1
        sub(/^\[/, "", id)
        sub(/(\/.*|\])$/, "", id)
    }
    /^  PASS: / && !/^  PASS: all 0 / { count[id]++ }
    /^  SKIP: / { skipped[id]++ }
    END {
        if (!n) exit 1
        for (i = 1; i <= n; i++) {
            id = ids[i]
            printf "[%s] %d passed, %d skipped\n", id, count[id], skipped[id]
            if (!count[id] || skipped[id]) bad = 1
        }
        exit bad
    }
' "$log"
