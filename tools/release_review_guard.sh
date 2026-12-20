#!/bin/sh
# Require a legibility review of the released candidate and permit only the
# documented release bookkeeping between that candidate and the release commit.
set -eu

: "${TAG:?TAG is required}"

rec="docs/release-reviews/$TAG.md"
[ -f "$rec" ] || {
    echo "::error::$rec is missing: every release commits its documentation and configuration review first (docs/release-reviews/README.md)." >&2
    exit 1
}

# Ask the remote for this version's predecessor.  Excluding $TAG matters when
# re-releasing an older tag: a newer release must not become its predecessor.
previous=$({ git ls-remote --tags --refs origin 'v*' | sed 's|.*refs/tags/||' |
    grep -vxF "$TAG"; echo "$TAG"; } |
    sort -V | awk -v t="$TAG" '$0 == t { print prev; exit } { prev = $0 }')
[ -n "$previous" ] || { echo "::error::no previous release tag found on origin" >&2; exit 1; }

range=$(sed -n 's/^Range: //p' "$rec" | head -1)
case "$range" in
    "$previous"..????????????????????????????????????????) ;;
    *) echo "::error::$rec Range must be $previous..<40-hex SHA>" >&2; exit 1 ;;
esac
reviewed=${range#"$previous"..}
case "$reviewed" in
    *[!0-9a-f]*) echo "::error::$rec Range candidate is not a 40-hex SHA" >&2; exit 1 ;;
esac

release=$(git rev-parse --verify 'HEAD^{commit}')
if ! git merge-base --is-ancestor "$reviewed" "$release"; then
    echo "::error::$rec Range candidate $reviewed is not an ancestor of release commit $release" >&2
    exit 1
fi

bad_paths=$(git diff --no-renames --name-only "$reviewed..$release" -- . \
    ':(exclude)docs/release-reviews/**' \
    ':(exclude)changes/**' \
    ':(exclude)VERSION' \
    ':(exclude)CHANGELOG.md')
if [ -n "$bad_paths" ]; then
    echo "::error::unreviewed changes after Range candidate $reviewed:" >&2
    printf '%s\n' "$bad_paths" >&2
    exit 1
fi

# The cut consumes the candidate's fragments. Reuse the PR gate to
# validate their deletion and reproduce CHANGELOG.md from that candidate.
# It checks the working tree, so require a clean release checkout first.
if ! git diff --quiet "$reviewed..$release" -- changes; then
    git diff --quiet "$release" -- . || { echo "::error::dirty release checkout" >&2; exit 1; }
    if git diff --quiet "$reviewed..$release" -- VERSION || [ "v$(cat VERSION)" != "$TAG" ]; then
        echo "::error::fragment changes require a version cut for $TAG" >&2
        exit 1
    fi
    bash tools/changelog_fragments.sh check "$reviewed"
fi

# Read the record as CommonMark does for fenced blocks: an opening fence is
# up to three spaces, then three or more backticks or tildes (a backtick
# fence's info string holds no backtick, so a one-line ```x``` is an inline
# span, not a fence); it closes only on the same character, at least as many
# times, with nothing after it. An unclosed fence fails closed: a record that
# hides its tail in an unterminated block is refused, not trusted.
if ! body=$(awk '
    function fence(line,   t, n) {
        # Strip up to three leading spaces by counting: some mawk builds
        # match /^ ? ? ?/ against one space only.
        k = 0
        while (k < 3 && substr(line, k + 1, 1) == " ") k++
        t = substr(line, k + 1)
        fc = substr(t, 1, 1)
        if (fc != "`" && fc != "~") return 0
        n = 0
        while (substr(t, n + 1, 1) == fc) n++
        if (n < 3) return 0
        fn = n; fr = substr(t, n + 1)
        return 1
    }
    {
        if (open_n) {
            if (fence($0) && fc == open_c && fn >= open_n && fr ~ /^[ \t]*$/) open_n = 0
            print ""
            next
        }
        if (fence($0) && !(fc == "`" && index(fr, "`"))) { open_c = fc; open_n = fn; print ""; next }
        print
    }
    END { if (open_n) exit 3 }
' "$rec"); then
    echo "::error::$rec has a fenced block that is never closed" >&2
    exit 1
fi

# Unfilled tokens outside code, with code spans found as CommonMark finds
# them: outside a span a backslash escapes the next character; a run of N
# backticks opens a span only if a later run of exactly N backticks closes it,
# and inside a span a backslash is literal; an unmatched run is prose. A span
# may run across the lines of a paragraph, and which runs pair depends on
# where the paragraph ends, so the record is read twice, a line at a time and
# a paragraph (blank-line block) at a time, and a token either reading leaves
# outside code is refused.
span_awk='
    {
        s = $0; L = length(s); out = ""; i = 1
        while (i <= L) {
            c = substr(s, i, 1)
            if (c == "\\" && i < L) { out = out substr(s, i + 1, 1); i += 2; continue }
            if (c != "`") { out = out c; i++; continue }
            n = 0
            while (substr(s, i + n, 1) == "`") n++
            j = i + n; close_at = 0
            while (j <= L) {
                if (substr(s, j, 1) != "`") { j++; continue }
                m = 0
                while (substr(s, j + m, 1) == "`") m++
                if (m == n) { close_at = j; break }
                j += m
            }
            if (close_at) { out = out " "; i = close_at + n }
            else { out = out substr(s, i, n); i += n }
        }
        print out
    }'
placeholder=$( { printf '%s\n' "$body" | awk "$span_awk"
                 printf '%s\n' "$body" | awk -v RS= "$span_awk"; } |
    { grep -Eo '[A-Z][A-Z0-9]*_[A-Z0-9_]+' || true; } | head -1)
if [ -n "$placeholder" ]; then
    echo "::error::$rec contains an unfilled release-review token '$placeholder'" >&2
    exit 1
fi

# The first Verdict line outside fenced blocks is the record's verdict; a
# fenced reproduction that quotes another verdict is an example, not the result.
verdict=$(printf '%s\n' "$body" | { grep '^Verdict: ' || true; } | head -1)
[ -n "$verdict" ] || { echo "::error::$rec has no 'Verdict:' line" >&2; exit 1; }
if ! printf '%s\n' "$verdict" | grep -Eq '^Verdict: PASS([^A-Za-z0-9_]|$)'; then
    echo "::error::$rec must record 'Verdict: PASS' (optionally followed by text), got '$verdict'" >&2
    exit 1
fi
echo "release review: $rec ($verdict)"
