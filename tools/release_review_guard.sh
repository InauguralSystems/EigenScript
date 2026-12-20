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

# The template's own placeholder names are refused anywhere, code included.
# grep -a throughout: GNU grep prints "binary file matches" and no match for a
# file it takes as binary (a NUL byte), which would empty these captures.
template=$(grep -aEo 'CANDIDATE_SHA|CRITIC_PENDING|REVIEW_PR' "$rec" | head -1) || :
if [ -n "$template" ]; then
    echo "::error::$rec contains the release-review placeholder '$template'" >&2
    exit 1
fi

# Ignore fenced blocks and inline code spans when looking for unfilled tokens.
placeholder=$(awk '
    /^[[:space:]]*(```|~~~)/ { fenced = !fenced; next }
    !fenced { print }
' "$rec" | sed -e 's/``[^`]*``//g' -e 's/`[^`]*`//g' |
    grep -aEo '[A-Z][A-Z0-9]*_[A-Z0-9_]+' | head -1)
if [ -n "$placeholder" ]; then
    echo "::error::$rec contains an unfilled release-review token '$placeholder'" >&2
    exit 1
fi

verdict=$(grep -a '^Verdict: ' "$rec" | head -1)
[ -n "$verdict" ] || { echo "::error::$rec has no 'Verdict:' line" >&2; exit 1; }
if ! printf '%s\n' "$verdict" | grep -Eq '^Verdict: PASS([^A-Za-z0-9_]|$)'; then
    echo "::error::$rec must record 'Verdict: PASS' (optionally followed by text), got '$verdict'" >&2
    exit 1
fi
echo "release review: $rec ($verdict)"
