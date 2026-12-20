#!/usr/bin/env bash
# Refuse a pull request whose commits carry a placeholder identity.
#
#   tools/commit_identity_check.sh BASE HEAD   check merge-base(BASE,HEAD)..HEAD
#   tools/commit_identity_check.sh --classify  read identities on stdin, one per
#                                              line (`email` or `trailer: VALUE`),
#                                              print `ok` or `bad: REASON` each
#   tools/commit_identity_check.sh --selftest  plant each fault in a temp repo
#
# Only the commits the pull request adds are read: merge-base(BASE,HEAD)..HEAD.
# History already on main is never judged, so an old commit there cannot block
# anyone. For each commit it reads three kinds of identity:
#   - the author email (%ae) and the committer email (%ce), not the mailmap forms;
#   - every `Co-authored-by:` line in the message, at the start of a line, any
#     letter case, anywhere in the body. git's own trailer parser sees only the
#     final paragraph, while a squashed message carries them mid-body, so the
#     line scan is the superset.
# A trailer value must parse as `Name <email>`. An email is a placeholder when
# it is empty or malformed (whitespace, angle brackets, no `@`, an empty side,
# a domain character outside [a-z0-9.-] such as git's `(none)`, an empty
# label), when its domain has no dot (`x@x`, `a@b`, `localhost`), when its top
# label is a reserved one (`invalid`, `test`, `localhost`, `example`), or when
# it is example.com, example.org, example.net or any `example.<tld>`, or a
# name under one of them.
#
# It fails closed: an unresolvable BASE or HEAD fails, and so does a walk that
# examined a different number of commits than `git rev-list --count` names
# (zero included). An empty range passes and says so.
set -euo pipefail
# Bytes, not characters: the patterns and ranges below mean the same thing in
# every locale, and a byte above 0x7f is never a letter.
export LC_ALL=C

# classify_email EMAIL -> prints a reason when EMAIL is a placeholder, nothing when real.
classify_email() {
    local e="$1" local_part domain d tld sld rest
    case "$e" in
        "") echo "the email is empty"; return ;;
        *[[:space:]]*|*"<"*|*">"*) echo "the email is malformed (whitespace or angle bracket)"; return ;;
        *@*) ;;
        *) echo "the email has no @"; return ;;
    esac
    local_part=${e%@*}; domain=${e##*@}
    [ -n "$local_part" ] || { echo "the email has nothing before the @"; return; }
    case "$local_part" in *@*) echo "the email has more than one @"; return ;; esac
    [ -n "$domain" ] || { echo "the email has no domain"; return; }
    d=$(printf '%s' "$domain" | tr '[:upper:]' '[:lower:]')
    # An internationalized domain may hold non-ASCII bytes (UTF-8); any other
    # character outside [a-z0-9.-], such as git's `(none)`, is malformed.
    rest=${d//[a-z0-9.-]/}
    case "$rest" in
        *[[:print:][:cntrl:]]*) echo "the domain '$domain' is malformed"; return ;;
    esac
    case "$d" in
        .*|*.|*..*) echo "the domain '$domain' has an empty label"; return ;;
        *.*) ;;
        *) echo "the domain '$domain' has no dot, so it is not a real mail domain"; return ;;
    esac
    tld=${d##*.}
    case "$tld" in
        invalid|test|localhost|example) echo "'.$tld' is a reserved top-level domain (RFC 2606/6761)"; return ;;
    esac
    rest=${d%.*}; sld=${rest##*.}
    # example.com/.org/.net, any example.<tld>, and every name under them.
    if [ "$sld" = example ]; then echo "'$d' is a reserved example domain (RFC 2606)"; return; fi
}

# `Name <email>`: a non-blank name, then one <...> that ends the line. In a
# variable, because bash 3.2 cannot parse this regex written inline.
TRAILER_RE='^[[:space:]]*([^<>]*[^<>[:space:]])[[:space:]]*<([^<>]*)>[[:space:]]*$'

# classify_trailer VALUE -> reason or nothing. VALUE is what follows `Co-authored-by:`.
classify_trailer() {
    local v="$1"
    if [[ "$v" =~ $TRAILER_RE ]]; then
        # The pattern demands a non-blank name before the <...>.
        classify_email "${BASH_REMATCH[2]}"
    else
        echo "the trailer does not parse as 'Name <email>'"
    fi
}

FIX_NAME='<Your Name>'
FIX_EMAIL='<your email>'
FB='FILTER_BRANCH_SQUELCH_WARNING=1 git filter-branch -f'

# filter_safe VALUE: true when VALUE can sit inside the filters below, a "..."
# string inside a '...' one: no quote, $, backquote or backslash.
filter_safe() {
    case "$1" in *"'"*|*'"'*|*'$'*|*'`'*|*'\'*) return 1 ;; esac
}

# fix_hint FIELD SHA BAD MB [LINE] -> the command that repairs this finding.
# git filter-branch rewrites only the field it is told to on the commits that
# carry the bad value, keeps every tree byte for byte (a merge's own changes
# and conflict resolutions included) and leaves every other identity alone.
# The trailer filter is awk, not grep -v: it drops the line whether or not it
# ends in a CR (trailer_lines shows it without one) and prints every other
# line byte for byte, and it succeeds when nothing is left.
# A rebase would drop or redo merges and stamp the person running it as the
# committer of everything after the bad commit.
fix_hint() {
    local field="$1" sha="$2" bad="$3" mb="$4" line="${5:-}" enc="${6:-}" var
    # ENC is "SHA ENCODING" for a commit in merge-base..HEAD stored in another
    # encoding than UTF-8. git log shows such a commit transcoded while the
    # filters read its stored bytes, and filter-branch rewrites it without its
    # encoding header, so no filter over that range is safe.
    if [ -n "$enc" ]; then
        echo "    # commit $(git rev-parse --short "${enc%% *}") in this range is stored as ${enc#* }, which a filter-branch"
        echo "    # rewrite would garble, so no filter is printed: fix $(git rev-parse --short "$sha") by hand, e.g. git rebase -i --rebase-merges $mb"
        return
    fi
    case "$field" in
        author|committer)
            var=$(printf '%s' "$field" | tr '[:lower:]' '[:upper:]')
            if filter_safe "$bad"; then
                echo "    $FB --env-filter 'if [ \"\$GIT_${var}_EMAIL\" = \"$bad\" ]; then export GIT_${var}_NAME=\"$FIX_NAME\" GIT_${var}_EMAIL=\"$FIX_EMAIL\"; fi' $mb..HEAD"
            else
                echo "    # the address holds a quote, \$, backquote or backslash, so no filter is printed:"
                echo "    # set the $field of $(git rev-parse --short "$sha") by hand, e.g. git rebase -i --rebase-merges $mb"
            fi ;;
        *)
            if filter_safe "$line"; then
                echo "    $FB --msg-filter 'awk -v bad=\"$line\" \"{ s = \\\$0; sub(/\\r\\\$/, \\\"\\\", s); if (s != bad) print }\"' $mb..HEAD    # deletes the line; to correct it instead, edit the message by hand"
            else
                echo "    # the line holds a quote, \$, backquote or backslash, so no filter is printed:"
                echo "    # edit the message of $(git rev-parse --short "$sha") by hand, e.g. git rebase -i --rebase-merges $mb"
            fi ;;
    esac
}

# The commits to read, oldest first. A function so the self-test can break it.
walk_commits() { git rev-list --reverse "$1..$2"; }

# trailer_lines SHA -> each `Co-authored-by:` line of its message, any letter case.
trailer_lines() {
    local msg line
    msg=$(git log -1 --format=%B "$1")
    while IFS= read -r line; do
        line=${line%$'\r'}
        case "$line" in [Cc][Oo]-[Aa][Uu][Tt][Hh][Oo][Rr][Ee][Dd]-[Bb][Yy]:*) printf '%s\n' "$line" ;; esac
    done <<< "$msg"
}

# message_encoding SHA -> the commit's `encoding` header unless it is UTF-8.
message_encoding() {
    local raw hdr h
    raw=$(git cat-file commit "$1")
    hdr=${raw%%$'\n\n'*}
    while IFS= read -r h; do
        case "$h" in
            "encoding "[Uu][Tt][Ff]-8|"encoding "[Uu][Tt][Ff]8) ;;
            "encoding "*) printf '%s\n' "${h#encoding }" ;;
        esac
    done <<< "$hdr"
}

check_range() {
    local base="$1" head="$2" mb tip want sha subject ae ce line value reason enc
    local commits=0 idents=0 bad=0
    base=$(git rev-parse --verify --quiet "$base^{commit}") || { echo "::error::commit-identity: BASE '$1' does not resolve to a commit (is the clone deep enough?)"; exit 1; }
    tip=$(git rev-parse --verify --quiet "$head^{commit}") || { echo "::error::commit-identity: HEAD '$2' does not resolve to a commit (is the clone deep enough?)"; exit 1; }
    mb=$(git merge-base "$base" "$tip") || { echo "::error::commit-identity: no merge base for $base and $tip (fetch more history)"; exit 1; }
    want=$(git rev-list --count "$mb..$tip")
    # Any commit the repair would rewrite that is stored in another encoding.
    enc=
    while IFS= read -r sha; do
        value=$(message_encoding "$sha")
        if [ -n "$value" ]; then enc="$sha $value"; break; fi
    done < <(git rev-list "$mb..$tip")
    report() {   # report FIELD VALUE REASON [LINE]
        bad=$((bad + 1))
        echo "::error::commit $sha ($subject): $1 '$2' is a placeholder identity: $3"
        case "$1" in
            author|committer)
                echo "  Put your real name and email (or your GitHub noreply address, ID+login at users.noreply.github.com)"
                echo "  in place of the two <...> values below, run it on your branch with a clean working tree,"
                echo "  then force-push. To repair it:" ;;
            *)
                echo "  Give the co-author's real address in that line, or delete the line: run this on your branch"
                echo "  with a clean working tree, then force-push. To repair it:" ;;
        esac
        fix_hint "$1" "$sha" "$2" "$mb" "${4:-}" "$enc"
    }
    while IFS= read -r sha; do
        commits=$((commits + 1))
        subject=$(git log -1 --format=%s "$sha")
        ae=$(git log -1 --format=%ae "$sha"); ce=$(git log -1 --format=%ce "$sha")
        idents=$((idents + 2))
        reason=$(classify_email "$ae"); [ -z "$reason" ] || report author "$ae" "$reason"
        reason=$(classify_email "$ce"); [ -z "$reason" ] || report committer "$ce" "$reason"
        while IFS= read -r line; do
            idents=$((idents + 1))
            value=${line#*:}
            reason=$(classify_trailer "$value"); [ -z "$reason" ] || report "Co-authored-by trailer" "${value# }" "$reason" "$line"
        done < <(trailer_lines "$sha")
    done < <(walk_commits "$mb" "$tip")
    echo "commit-identity: examined $commits commits and $idents identities in ${mb:0:12}..${tip:0:12} (rev-list names $want)"
    if [ "$commits" -ne "$want" ]; then
        echo "::error::commit-identity: examined $commits commits but the range holds $want; the walk is broken"
        exit 1
    fi
    [ "$want" -gt 0 ] || echo "commit-identity: empty range, nothing to check"
    if [ "$bad" -gt 0 ]; then
        echo "commit-identity: FAIL: $bad placeholder identities"
        exit 1
    fi
    echo "commit-identity: OK"
}

classify_stdin() {
    local line reason
    while IFS= read -r line; do
        case "$line" in
            "trailer: "*) reason=$(classify_trailer "${line#trailer: }") ;;
            *) reason=$(classify_email "$line") ;;
        esac
        if [ -z "$reason" ]; then echo "ok $line"; else echo "bad $line: $reason"; fi
    done
}

selftest() {
    local fail=0 n=0 out rc
    d=$(mktemp -d "${TMPDIR:-/tmp}/commit_identity.XXXXXX"); trap 'rm -rf "$d"' EXIT
    # No editor: an interactive command a broken hint emits fails instead of hanging.
    export GIT_CONFIG_NOSYSTEM=1 HOME="$d/home" GIT_EDITOR=false GIT_SEQUENCE_EDITOR=false; mkdir -p "$HOME"
    git -C "$d" init -q; git -C "$d" symbolic-ref HEAD refs/heads/base
    G() { git -C "$d" -c user.name=Base -c user.email=base@users.noreply.github.com "$@"; }
    G commit -q --allow-empty -m root
    # The old placeholder on the base must never be judged.
    git -C "$d" -c user.name=x -c user.email=x@x commit -q --allow-empty -m "old placeholder on main"
    ok() { n=$((n + 1)); echo "  PASS: $1"; }
    no() { n=$((n + 1)); fail=$((fail + 1)); echo "  FAIL: $1"; }

    # ---- classifier: every reject class ----
    want_bad() { local r; r=$(classify_email "$1"); if [ -n "$r" ]; then ok "reject email '$1' ($r)"; else no "email '$1' was accepted"; fi; }
    want_ok()  { local r; r=$(classify_email "$1"); if [ -z "$r" ]; then ok "accept email '$1'"; else no "email '$1' rejected: $r"; fi; }
    # want_bad_r EMAIL REASON-REGEX: rejected, and for the stated reason.
    want_bad_r() { local r; r=$(classify_email "$1"); if [[ $r =~ $2 ]]; then ok "reject email '$1' ($r)"; else no "email '$1' gave '$r', want /$2/"; fi; }
    want_bad_t() { local r; r=$(classify_trailer "$1"); if [ -n "$r" ]; then ok "reject trailer '$1' ($r)"; else no "trailer '$1' was accepted"; fi; }
    want_bad_t_r() { local r; r=$(classify_trailer "$1"); if [[ $r =~ $2 ]]; then ok "reject trailer '$1' ($r)"; else no "trailer '$1' gave '$r', want /$2/"; fi; }
    want_ok_t()  { local r; r=$(classify_trailer "$1"); if [ -z "$r" ]; then ok "accept trailer '$1'"; else no "trailer '$1' rejected: $r"; fi; }
    want_bad x@x; want_bad a@b; want_bad noreply@localhost; want_bad dev@localhost.localhost
    want_bad me@example.com; want_bad me@EXAMPLE.COM; want_bad me@example.org; want_bad me@example.net
    want_bad me@sub.example.org; want_bad me@example.io; want_bad me@mail.example
    want_bad me@host.invalid; want_bad me@foo.test
    want_bad_r "" 'is empty'; want_bad "no-at-sign"; want_bad "@gmail.com"; want_bad_r "me@" 'no domain'; want_bad "me@gmail..com"
    want_bad_r "typo@@gmail.com" 'more than one @'; want_bad_r "a@b@gmail.com" 'more than one @'; want_bad "me@.gmail.com"; want_bad "me@gmail.com."; want_bad "me@host.(none)"; want_bad "me @gmail.com"
    want_bad_t " x <x@x>"; want_bad_t_r " Name <>" 'is empty'; want_bad_t " Name <me@example.com>"; want_bad_t " Name"
    want_bad_t " me@gmail.com"; want_bad_t " <me@gmail.com>"; want_bad_t " Name <me@gmail.com"; want_bad_t ""
    want_bad_t " Name <a@b> trailing"
    # ---- classifier: the real forms on main, and near misses of each rule ----
    want_ok noreply@anthropic.com; want_ok codex@openai.com; want_ok noreply@openai.com; want_ok noreply@github.com
    want_ok 41898282+github-actions[bot]@users.noreply.github.com; want_ok 49699333+dependabot[bot]@users.noreply.github.com
    want_ok 75166987+Nitjsefnie@users.noreply.github.com; want_ok dyk1454683243-sudo@users.noreply.github.com
    want_ok InauguralPhysicist@gmail.com; want_ok jon92087@yahoo.com; want_ok cursoragent@cursor.com; want_ok noreply@kimi.com
    want_ok "user@$(printf 'm\303\274nchen').de"; want_ok user@xn--mnchen-3ya.de; want_ok "$(printf 'j\303\266rg')@gmail.com"; want_bad me@host_name.com
    want_ok x@test.com; want_ok test@gmail.com; want_ok a@myexample.com; want_ok a@contest.dev; want_ok a@examples.com; want_ok Me@Gmail.COM
    want_ok_t " Claude Opus 4.6 (1M context) <noreply@anthropic.com>"; want_ok_t " Codex <codex@openai.com>"
    want_ok_t " GPT-5.6-Luna <noreply@openai.com>"; want_ok_t " Peter Z <75166987+Nitjsefnie@users.noreply.github.com>"
    want_ok_t " dependabot[bot] <49699333+dependabot[bot]@users.noreply.github.com>"
    want_ok_t " github-actions[bot] <41898282+github-actions[bot]@users.noreply.github.com>"

    # ---- range walk on real commits ----
    # case_ NAME WANT_RC WANT_REGEX SETUP: branch from base, run SETUP, check base..HEAD.
    case_() {
        local name="$1" want_rc="$2" want_re="$3"; shift 3
        git -C "$d" checkout -q -B "t$n" base
        ( cd "$d" && eval "$*" )
        out=$(cd "$d" && eval "${CASE_PRE:-:}" && check_range "${CASE_BASE:-base}" HEAD 2>&1) && rc=0 || rc=$?
        if [ "$rc" = "$want_rc" ] && [[ $out =~ $want_re ]]; then
            ok "$name"
        else
            no "$name: rc=$rc, want $want_rc and /$want_re/; output:"; printf '%s\n' "$out" | sed 's/^/      /'
        fi
    }
    C='git -c user.name=Real -c user.email=real@users.noreply.github.com'
    case_ "clean range passes, old placeholder on base not judged" 0 'examined 1 commits and 2 identities.*rev-list names 1' "$C commit -q --allow-empty -m clean"
    case_ "empty range passes and says so" 0 'empty range' ":"
    case_ "author placeholder fails" 1 "author 'x@x' is a placeholder" "$C commit -q --allow-empty --author='x <x@x>' -m bad"
    case_ "committer placeholder fails" 1 "committer 'me@example.com' is a placeholder" "git -c user.name=Me -c user.email=me@example.com commit -q --allow-empty --author='Real <real@users.noreply.github.com>' -m bad"
    case_ "trailer placeholder fails" 1 "Co-authored-by trailer 'x <x@x>'" "$C commit -q --allow-empty -m bad -m 'Co-authored-by: x <x@x>'"
    case_ "lower-case mid-body trailer fails" 1 "trailer 'Bot <bot@localhost>'" "$C commit -q --allow-empty -m bad -m 'co-authored-by: Bot <bot@localhost>' -m 'more text after it'"
    case_ "unparseable trailer fails" 1 "does not parse as 'Name <email>'" "$C commit -q --allow-empty -m bad -m 'Co-authored-by: just a name'"
    case_ "real trailers pass" 0 'examined 1 commits and 4 identities' "$C commit -q --allow-empty -m ok -m 'Co-authored-by: Codex <codex@openai.com>
Co-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>'"
    case_ "fault in a middle commit names that commit" 1 "commit [0-9a-f]{40} \\(middle\\): author 'a@b'" "$C commit -q --allow-empty -m first; $C commit -q --allow-empty --author='a <a@b>' -m middle; $C commit -q --allow-empty -m last"
    case_ "message gives a fix command" 1 "filter-branch -f --env-filter 'if \\[ \"\\\$GIT_AUTHOR_EMAIL\" = \"a@b\" \\]" "$C commit -q --allow-empty --author='a <a@b>' -m middle; $C commit -q --allow-empty -m last"
    # main moved on with a placeholder commit and the branch merged it: that commit is main's, not the PR's.
    CASE_BASE=main2 case_ "main merged into the branch is not judged" 0 'examined 2 commits and 4 identities.*rev-list names 2' "git branch -f main2 base; git checkout -q main2; git -c user.name=x -c user.email=x@x commit -q --allow-empty -m 'later placeholder on main'; git checkout -q t$n; $C commit -q --allow-empty -m mine; $C merge -q --no-edit main2"
    case_ "merge commits in range are walked" 0 'examined 3 commits and 6 identities.*rev-list names 3' "git checkout -q -b side; $C commit -q --allow-empty -m s; git checkout -q t$n; $C commit -q --allow-empty -m m; $C merge -q --no-edit side"
    CASE_BASE=nosuch case_ "unresolvable BASE fails" 1 "BASE 'nosuch' does not resolve" "$C commit -q --allow-empty -m one"
    # Zero examined on a non-empty range: a walk that lists nothing must fail, not print OK.
    CASE_PRE='walk_commits() { :; }' case_ "zero examined on a non-empty range fails" 1 'examined 0 commits .*rev-list names 1' "$C commit -q --allow-empty -m one"
    # A walk that drops a commit fails the same way.
    CASE_PRE='walk_commits() { git rev-list --reverse "$1..$2" | tail -n +2; }' case_ "a walk that skips a commit fails" 1 'examined 1 commits .*rev-list names 2' "$C commit -q --allow-empty --author='x <x@x>' -m one; $C commit -q --allow-empty -m two"
    # The fix commands, run verbatim with the two placeholders filled, repair
    # the range and keep every tree: the rewrite touches identities only.
    fixrun() {
        local name="$1" setup="$2" cmd tree
        git -C "$d" checkout -q -B "t$n" base
        ( cd "$d" && eval "$setup" ) >/dev/null
        tree=$(git -C "$d" rev-parse 'HEAD^{tree}')
        cmd=$(cd "$d" && check_range base HEAD 2>&1 | grep -A1 'To repair it:' | sed -n '2p' || :)
        cmd=${cmd//$FIX_NAME/Real}; cmd=${cmd//$FIX_EMAIL/real@users.noreply.github.com}
        if [ -n "$cmd" ] && ( cd "$d" && eval "$cmd" ) >/dev/null 2>&1 &&
                [ "$(git -C "$d" rev-parse 'HEAD^{tree}')" = "$tree" ] &&
                out=$(cd "$d" && check_range base HEAD 2>&1); then
            ok "$name"
        else
            no "$name: '$cmd' did not repair the range"; printf '%s\n' "${out:-}" | sed 's/^/      /'
        fi
    }
    # still NAME TEST: a property of the repaired branch.
    still() { if ( cd "$d" && eval "$2" ); then ok "$1"; else no "$1: it did not hold"; fi; }
    X='git -c user.name=x -c user.email=x@x'
    K='git -c user.name=Codex -c user.email=codex@openai.com'
    touch "$d/f"; git -C "$d" checkout -q base; git -C "$d" add f; G commit -q -m "add f"
    fixrun "fix: author on the tip" "echo 1 >> f; $C commit -q -a --author='x <x@x>' -m bad"
    fixrun "fix: author on a middle commit" "echo 1 >> f; $C commit -q -a --author='x <x@x>' -m bad; echo 2 >> f; $K commit -q -a -m codex"
    still "fix: the later commit kept its Codex author and committer" '[ "$(git log -1 --format=%ae/%ce)" = codex@openai.com/codex@openai.com ]'
    fixrun "fix: malformed middle author" "echo 1 >> f; $C commit -q -a --author='x <broken@host.(none)>' -m bad; echo 2 >> f; $K commit -q -a -m codex"
    still "fix: the later author survived a malformed-address repair" '[ "$(git log -1 --format=%ae)" = codex@openai.com ]'
    fixrun "fix: empty middle author" "echo 1 >> f; $C commit -q -a --author='x <>' -m bad; echo 2 >> f; $K commit -q -a -m codex"
    still "fix: the later author survived an empty-address repair" '[ "$(git log -1 --format=%ae)" = codex@openai.com ]'
    fixrun "fix: committer on the tip" "echo 1 >> f; $X commit -q -a --author='Real <real@users.noreply.github.com>' -m bad"
    fixrun "fix: committer on a middle commit" "echo 1 >> f; $X commit -q -a --author='Real <real@users.noreply.github.com>' -m bad; echo 2 >> f; $K commit -q -a -m last"
    still "fix: the later commit kept its Codex committer" '[ "$(git log -1 --format=%ce)" = codex@openai.com ]'
    # A merge whose tree holds a change of its own (a conflict resolution, say):
    # a rebase drops it, the repair must not.
    fixrun "fix: a placeholder merge keeps its own change" "git checkout -q -b side$n; echo s >> s; git add s; $C commit -q -m side; git checkout -q t$n; echo 1 >> f; $C commit -q -a -m main-side; $X merge -q --no-ff --no-commit side$n; echo merge-only > m; git add m; $C commit -q --author='x <x@x>' -m 'bad merge'; echo 2 >> f; $C commit -q -a -m after"
    still "fix: the merge is still a merge holding its own file" '[ "$(git rev-list --merges --count base..HEAD)" = 1 ] && [ "$(git show HEAD^:m)" = merge-only ]'
    fixrun "fix: trailer line deleted" "echo 1 >> f; $C commit -q -a -m bad -m 'Body text stays.' -m 'Co-authored-by: x <x@x>
Co-authored-by: Codex <codex@openai.com>'; echo 2 >> f; $C commit -q -a -m after"
    still "fix: the rest of the message survived the trailer repair" 'm=$(git log -1 --format=%B HEAD^); [[ $m == *"Body text stays."* && $m == *"Co-authored-by: Codex <codex@openai.com>"* && $m != *"x <x@x>"* ]]'
    printf 'crlf\r\n\r\nCo-authored-by: x <x@x>\r\nCo-authored-by: Codex <codex@openai.com>\r\n' > "$d/crlf.msg"
    fixrun "fix: a CRLF trailer line" "echo 1 >> f; $C commit -q -a --cleanup=verbatim -F crlf.msg"
    still "fix: the CRLF message kept its other lines byte for byte" 'm=$(git log -1 --format=%B); cr=$(printf "\r"); [[ $m == *"Codex <codex@openai.com>$cr"* && $m == "crlf$cr"* && $m != *"x <x@x>"* ]]'
    # A message stored as ISO-8859-1: the trailer is still found, and the repair is by hand.
    case_ "a trailer in a non-UTF-8 message is found and repaired by hand" 1 "Co-authored-by trailer 'Ren.* <x@x>'.*stored as ISO-8859-1.*no filter is printed" "printf 'latin\\n\\nCo-authored-by: Ren\\351 <x@x>\\n' > l1.msg; $C -c i18n.commitEncoding=ISO-8859-1 commit -q --allow-empty -F l1.msg"
    case_ "an author in a non-UTF-8 commit gets the by-hand repair" 1 "author 'x@x'.*stored as ISO-8859-1.*no filter is printed" "printf 'latin\\n' > l1.msg; $C -c i18n.commitEncoding=ISO-8859-1 commit -q --allow-empty --author='x <x@x>' -F l1.msg"
    case_ "a non-UTF-8 commit elsewhere in the range blocks the filter" 1 "author 'x@x'.*stored as ISO-8859-2.*no filter is printed" "$C commit -q --allow-empty --author='x <x@x>' -m bad; printf 'Name: \\243ukasz\\n' > l2.msg; $C -c i18n.commitEncoding=ISO-8859-2 commit -q --allow-empty -F l2.msg"
    fixrun "fix: a message that is only the bad trailer" "echo 1 >> f; $C commit -q -a -m 'Co-authored-by: x <x@x>'; echo 2 >> f; $C commit -q -a -m after"
    out=$(fix_hint author 0123456789012345678901234567890123456789 "it's\$bad" base 2>/dev/null || :)
    if [[ $out == *"by hand"* && $out != *"filter-branch"* ]]; then ok "fix: an unquotable address gets a by-hand repair, not a filter"; else no "fix: an unquotable address gets a by-hand repair, not a filter: it gave $out"; fi
    out=$(fix_hint "Co-authored-by trailer" 0123456789012345678901234567890123456789 'x' base 'Co-authored-by: a"b <a@b>' 2>/dev/null || :)
    if [[ $out == *"by hand"* && $out != *"filter-branch"* ]]; then ok "fix: an unquotable trailer line gets a by-hand repair"; else no "fix: an unquotable trailer line gets a by-hand repair: it gave $out"; fi

    [ "$n" -eq "$SELFTEST_PLAN" ] || { echo "commit_identity_check selftest: ran $n cases, want $SELFTEST_PLAN"; exit 1; }
    echo "PLAN: $n"
    echo "commit_identity_check selftest: $((n - fail)) of $n passed"
    [ "$fail" -eq 0 ]
}
SELFTEST_PLAN=98

usage() { echo "usage: tools/commit_identity_check.sh BASE HEAD | --classify | --selftest" >&2; exit 2; }
case "${1:-}" in
    --selftest) [ $# -eq 1 ] || usage; selftest ;;
    --classify) [ $# -eq 1 ] || usage; classify_stdin ;;
    -*|"") usage ;;
    *) [ $# -eq 2 ] || usage; check_range "$1" "$2" ;;
esac
