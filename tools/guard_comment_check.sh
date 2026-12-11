#!/usr/bin/env bash
# #2601: no comment in src/*.c or src/*.h may describe an argument guard as
# raising only under EIGS_STRICT. Since #2502 (fixed by #2510) ARG_GUARD,
# STRICT_REQUIRE and STRICT_LIST_MAX raise
# type_mismatch in every EIGS_STRICT state, and EIGS_STRICT is only the opt-in
# IEEE arithmetic trap. Comments written before that still said "raise under
# strict, unchanged otherwise", and nothing failed when the behaviour moved.
#
# Population: every C comment (block and line) outside string and character
# literals, in the files named under "Files" below, joined to one line,
# lower-cased, with its whitespace squeezed. Consecutive // lines are one
# comment when every line after the first has no code before its //; the
# first may follow code. Each STALE pattern below is searched in that text, so
# a phrase wrapped over two comment lines is still found. A hit is reported
# with its source line and the sentence around it.
#
# STALE holds the phrasings the #2601 sweep found on main at 83c3fb3, plus
# two that match nothing there ("only under strict", "silent otherwise") but
# say the same thing another way. "raises under EIGS_STRICT" counts only when
# EIGS_STRICT is not followed by "=" or "_", so "raises under EIGS_STRICT=1"
# (the opt-in arithmetic trap) is not a hit. It is a vocabulary, not a parser of
# meaning: a stale comment worded some other way passes this check. Several
# patterns are plain English ("with the flag off", "unchanged otherwise",
# "compatibility mode"), so a later comment that uses them about something
# other than a guard turns [2601] red; reword it, or add a reviewed waiver
# (the row pins the waiver count, so that edits the row too).
#
# WAIVERS: a hit is allowed only when its file and its whole sentence equal a
# waiver's exactly; a waiver that no hit uses is red, so an edited, moved or
# deleted waived comment is re-reviewed.
#
# Exit: 0 OK; 1 stale comment or unused waiver; 2 the scan itself failed
# (no files, no comments, no guard sites, unterminated comment, awk error).
#
# Files: with no argument, the tracked src/*.c and src/*.h, so a build product
# such as src/lsp_stdlib_index.h (made by `make lsp`) never changes the
# verdict; the untracked files the glob also lists are named as not scanned.
# git runs with safe.directory set to this tree, because CI jobs that run in a
# container see a checkout owned by another user. In a checkout (this tree has
# a .git), a git that still refuses is a scan failure (exit 2), never a wider
# population. Only a tree with no .git, or a given SRC_DIR, scans every *.c and
# *.h there.
#
# Usage: tools/guard_comment_check.sh [SRC_DIR]    (default: this tree's src)
#        tools/guard_comment_check.sh --selftest   (planted cases; a tools/selftests.txt row)
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"

# --selftest: each case runs this script as a separate process on a planted
# directory (or with git made to refuse) and checks its exit code and its own
# words. Exit 0 only when every case ran and passed.
if [ "${1:-}" = "--selftest" ]; then
    st_pass=0; st_fail=0; st_run=0
    st_dir=$(mktemp -d "${TMPDIR:-/tmp}/guard_comment_selftest.XXXXXX") || { echo "SELFTEST FAILED: mktemp"; exit 1; }
    trap 'rm -rf "$st_dir"' EXIT
    st_case() {   # NAME WANT_RC REQUIRED_LINE_ERE OUTPUT RC
        st_run=$((st_run + 1))
        if [ "$5" -eq "$2" ] && grep -qE "$3" <<< "$4"; then
            st_pass=$((st_pass + 1)); echo "  PASS: $1"
        else
            st_fail=$((st_fail + 1)); echo "  FAIL: $1 (rc=$5, wanted $2 and a line matching $3); output follows"
            printf '%s\n' "$4" | sed 's/^/    | /'
        fi
    }
    st_plant() {  # DIR LINE... : write DIR/plant.c from the given lines
        mkdir -p "$1"; d=$1; shift; printf '%s\n' "$@" > "$d/plant.c"
    }
    # 1. A trailing // comment continued by a // line below it is one comment
    #    (#2691 review): the phrase wrapped across the two lines is found and
    #    reported at the first line.
    st_plant "$st_dir/trailing" 'void f(void) {' \
        '    ARG_GUARD(1, "f", "x", 0); // this guard raises under' \
        '                              // strict and does nothing else' '}'
    out=$(bash "$0" "$st_dir/trailing" 2>&1); rc=$?
    st_case "a phrase wrapped from a trailing // comment onto the next line is found" 1 \
        '^STALE: [^ ]*plant[.]c:2: this guard raises under strict and does nothing else$' "$out" "$rc"
    # 2. The shape the scan already joined: two full-line // comments.
    st_plant "$st_dir/full" 'void f(void) {' '    // this guard raises under' \
        '    // strict and does nothing else' '    ARG_GUARD(1, "f", "x", 0);' '}'
    out=$(bash "$0" "$st_dir/full" 2>&1); rc=$?
    st_case "a phrase wrapped over two full-line // comments is found" 1 \
        '^STALE: [^ ]*plant[.]c:2: this guard raises under strict and does nothing else$' "$out" "$rc"
    # 3. Control: code between the two comments ends the first one, so nothing
    #    is joined and nothing is stale (rc 1 only for the unused waiver).
    st_plant "$st_dir/split" 'void f(void) {' \
        '    ARG_GUARD(1, "f", "x", 0); // this guard raises under' \
        '    ARG_GUARD(2, "f", "x", 0); // strict and does nothing else' '}'
    out=$(bash "$0" "$st_dir/split" 2>&1); rc=$?
    st_case "two trailing comments on two code lines are not joined" 1 \
        'stale_sentences=0$' "$out" "$rc"
    # 4. In a checkout, a git that refuses leaves the tracked population
    #    unknown: exit 2, never a scan of every file in src/ (#2691 review).
    out=$(LC_ALL=C GIT_DIR=/nonexistent-guard-comment-selftest bash "$0" 2>&1); rc=$?
    st_case "a git that refuses the checkout fails the scan" 2 \
        '^guard-comment: ERROR: git ls-files failed in .*fatal: .*nonexistent-guard-comment-selftest' "$out" "$rc"
    if grep -q '^guard-comment: population=every' <<< "$out"; then
        st_fail=$((st_fail + 1)); echo "  FAIL: the refused scan widened its population to every file"
    fi
    # 5. A runner's global safe.directory entry must not mask removal of the
    #    command's checkout-specific exception.
    out=$(GIT_CONFIG_NOSYSTEM=1 GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_COUNT=0 \
        GIT_TEST_ASSUME_DIFFERENT_OWNER=1 bash "$0" 2>&1); rc=$?
    st_case "a different checkout owner still gives a tracked scan" 0 \
        '^guard-comment: population=git-tracked ' "$out" "$rc"
    # 6. With tracing enabled, the checker must produce the same report.
    GIT_TRACE=0 bash "$0" > "$st_dir/plain" && \
        GIT_TRACE=2 bash "$0" > "$st_dir/traced" 2>"$st_dir/trace" && \
        diff -u "$st_dir/plain" "$st_dir/traced"
    rc=$?
    if [ -f "$st_dir/traced" ]; then out=$(cat "$st_dir/traced"); else out=$(cat "$st_dir/plain"); fi
    st_case "Git trace preserves the tracked population and verdict" 0 \
        '^guard-comment: OK$' "$out" "$rc"
    echo "guard-comment selftest: $st_run case(s) run, $st_pass passed, $st_fail failed"
    [ "$st_run" -eq 6 ] && [ "$st_fail" -eq 0 ] && [ "$st_pass" -eq 6 ] || exit 1
    exit 0
fi
SRC_DIR="${1:-$ROOT/src}"

# One lower-case ERE per line, matched against the joined comment text.
STALE='raises? under strict
raises? under eigs_strict($|[^=_])
(does nothing|no-op|unchanged|byte-identical|untouched|unaffected) otherwise
non-strict (is|path|result|still|stand-in)
legacy non-strict
with (the )?(strict|flag) off
flag-off path
eigs_strict=0 path
under eigs_strict=0
soft (half|argument) (returns|is evaluated)
compatibility mode
default path byte-identical
(gated on|block above) strict-guard|strict-guard block
soft half (still )?(records|replays)
only under (eigs_)?strict
silent otherwise'

# reason|file|exact sentence (lower-case, whitespace squeezed, as reported).
WAIVERS='json_decode has its own strict-decode flag (#495/#724), not an argument guard|src/builtins.c|recoverable conditions therefore never touch g_json_parse_err: lenient callers receive the complete document with u+fffd in the one bad string, and only builtin_json_decode reads this flag to raise under strict decode.'

die() { echo "guard-comment: ERROR: $*"; exit 2; }

[ -d "$SRC_DIR" ] || die "no source directory $SRC_DIR"
files=()
if [ $# -eq 0 ] && [ -e "$ROOT/.git" ]; then
    git_err=$(mktemp "${TMPDIR:-/tmp}/guard_comment_git.XXXXXX") || die "could not create Git diagnostic file"
    trap 'rm -f "$git_err"' EXIT
    tracked=$(git -c safe.directory="$ROOT" -C "$ROOT" ls-files -- 'src/*.c' 'src/*.h' 2>"$git_err") \
        || die "git ls-files failed in $ROOT, so the tracked population is unknown: $(<"$git_err")"
    cat "$git_err" >&2
    tracked_top=""
    while IFS= read -r p; do
        case "$p" in
            "") continue ;;
            src/*/*) continue ;;
        esac
        [ -f "$ROOT/$p" ] || die "tracked file $p is missing from the working tree"
        files+=("$ROOT/$p")
        tracked_top="$tracked_top
$p"
    done <<< "$tracked"
    not_scanned=""
    n_not_scanned=0
    for f in "$SRC_DIR"/*.c "$SRC_DIR"/*.h; do
        [ -f "$f" ] || continue
        case "$tracked_top
" in
            *"
src/${f##*/}
"*) ;;
            *) not_scanned="$not_scanned src/${f##*/}"; n_not_scanned=$((n_not_scanned + 1)) ;;
        esac
    done
    echo "guard-comment: population=git-tracked not_scanned=$n_not_scanned${not_scanned:+:$not_scanned}"
else
    # An unmatched glob word is not a file.
    for f in "$SRC_DIR"/*.c "$SRC_DIR"/*.h; do
        [ -f "$f" ] && files+=("$f")
    done
    echo "guard-comment: population=every *.c and *.h in $SRC_DIR"
fi
nfiles=${#files[@]}
[ "$nfiles" -gt 0 ] || die "no *.c or *.h files in $SRC_DIR"

AWK_PROG='
function piece(t,   x) {
    x = t
    gsub(/[ \t\r]+/, " ", x)
    sub(/^ /, "", x)
    while (substr(x, 1, 1) == "*") x = substr(x, 2)
    sub(/^ /, "", x)
    sub(/ $/, "", x)
    return x
}
function add(t, ln,   x) {
    x = piece(t)
    if (x == "") return
    if (ctext != "") ctext = ctext " "
    nmap++; moff[nmap] = length(ctext) + 1; mln[nmap] = ln
    ctext = ctext x
}
function start(ln) { ctext = ""; nmap = 0; cstart = ln }
function line_at(off,   k, best) {
    best = cstart
    for (k = 1; k <= nmap; k++) if (moff[k] <= off) best = mln[k]
    return best
}
function sentence(text, at, len,   pre, b, i, rest, e) {
    pre = substr(text, 1, at - 1); b = 0
    while ((i = index(substr(pre, b + 1), ". ")) > 0) b = b + i + 1
    SB = b + 1
    rest = substr(text, at + len)
    e = index(rest, ". ")
    if (e > 0) return substr(text, b + 1, at + len + e - 1 - b)
    return substr(text, b + 1)
}
function emit(   t, p, off, rest, abs, s, n, k, key) {
    comments++
    t = tolower(ctext)
    n = 0
    for (p = 1; p <= npat; p++) {
        off = 0
        # match() takes a variable, never a substr() call: under BWK awk
        # 20231127 (original-awk) a while (match(substr(t, off + 1), re)) loop
        # set RSTART to -1 on some iterations; the same loop over a variable
        # agreed with mawk, gawk and busybox awk.
        rest = t
        while (match(rest, pat[p])) {
            abs = off + RSTART
            s = sentence(t, abs, RLENGTH)
            if (!(s in hitpat)) { n++; order[n] = s; hitln[s] = line_at(SB); hitpat[s] = pat[p] }
            else if (index(hitpat[s], pat[p]) == 0) hitpat[s] = hitpat[s] "; " pat[p]
            off = abs + (RLENGTH > 0 ? RLENGTH : 1) - 1
            rest = substr(t, off + 1)
        }
    }
    for (k = 1; k <= n; k++) {
        s = order[k]
        key = fname "|" s
        if (key in waived) used[key] = 1
        else {
            stale++
            printf "STALE: %s:%d: %s\n    matched: %s\n", fname, hitln[s], s, hitpat[s]
        }
        delete hitpat[s]; delete hitln[s]
    }
}
function guards(code,   n) {
    while (match(code, "(ARG_GUARD|STRICT_REQUIRE|STRICT_LIST_MAX)[(]")) {
        sites++
        code = substr(code, RSTART + RLENGTH)
    }
}
function flush_line_comment() {
    if (lpend) { emit(); lpend = 0 }
}
BEGIN {
    npat = split(ENVIRON["GCC_STALE"], pat, "\n")
    nw = split(ENVIRON["GCC_WAIVERS"], wl, "\n")
    for (k = 1; k <= nw; k++) {
        i = index(wl[k], "|")
        if (i == 0 || index(substr(wl[k], i + 1), "|") == 0) { print "guard-comment: ERROR: waiver not in reason|file|sentence form: " wl[k]; bad = 2; exit 2 }
        waived[substr(wl[k], i + 1)] = 1
    }
}
FNR == 1 {
    if (inblock) { print "guard-comment: ERROR: unterminated comment opened at " fname ":" cstart; bad = 2; exit 2 }
    flush_line_comment()
    files++
    fname = FILENAME
    if (index(fname, ENVIRON["GCC_ROOT"]) == 1) fname = "src/" substr(fname, length(ENVIRON["GCC_ROOT"]) + 1)
}
{
    s = $0
    if (lpend && lline != FNR - 1) flush_line_comment()
    if (inblock) {
        e = index(s, "*/")
        if (e == 0) { add(s, FNR); next }
        add(substr(s, 1, e - 1), FNR); emit(); inblock = 0
        s = substr(s, e + 2)
    }
    code = ""
    while (s != "" && match(s, "[/][*]|[/][/]|[\"\047]")) {
        tok = substr(s, RSTART, RLENGTH)
        code = code substr(s, 1, RSTART - 1)
        s = substr(s, RSTART + RLENGTH)
        if (tok == "/*") {
            flush_line_comment()
            start(FNR)
            e = index(s, "*/")
            if (e == 0) { add(s, FNR); inblock = 1; s = ""; break }
            add(substr(s, 1, e - 1), FNR); emit()
            s = substr(s, e + 2)
        } else if (tok == "//") {
            if (lpend && lline == FNR - 1 && code ~ /^[ \t]*$/) {
                add(s, FNR)
            } else {
                flush_line_comment()
                start(FNR); add(s, FNR)
            }
            lpend = 1; lline = FNR
            s = ""
        } else {
            while (1) {
                bq = index(s, tok); bs = index(s, "\\")
                if (bq == 0) { s = ""; break }
                if (bs > 0 && bs < bq) { s = substr(s, bs + 2); continue }
                s = substr(s, bq + 1); break
            }
        }
    }
    guards(code s)
}
END {
    if (bad) exit bad
    if (inblock) { print "guard-comment: ERROR: unterminated comment opened at " fname ":" cstart; exit 2 }
    flush_line_comment()
    unused = 0
    for (w in waived) if (!(w in used)) { unused++; print "UNUSED WAIVER: " w }
    nused = 0
    for (w in used) nused++
    printf "guard-comment: files=%d comments=%d guard_sites=%d patterns=%d waivers=%d waivers_used=%d stale_sentences=%d\n", files, comments, sites, npat, nw, nused, stale
    if (files != ENVIRON["GCC_NFILES"]) { print "guard-comment: ERROR: examined " files " files, the population lists " ENVIRON["GCC_NFILES"]; exit 2 }
    if (comments == 0 || sites == 0) { print "guard-comment: ERROR: the scan found no comments or no guard sites"; exit 2 }
    if (stale || unused) { print "guard-comment: FAIL: " stale + 0 " stale sentence(s), " unused " unused waiver(s) (#2601: guards raise in every EIGS_STRICT state since #2502)"; exit 1 }
    print "guard-comment: OK"
}
'

out=$(GCC_STALE="$STALE" GCC_WAIVERS="$WAIVERS" GCC_NFILES="$nfiles" GCC_ROOT="$SRC_DIR/" \
    awk "$AWK_PROG" "${files[@]}" 2>&1)
rc=$?
[ -n "$out" ] && printf '%s\n' "$out"
# A verdict needs the line that states it: an awk that died early (syntax or
# I/O error, any exit code) is a scan failure, never a pass or a stale hit.
case "$rc" in
    0) case "$out" in *"guard-comment: OK") exit 0 ;; esac ;;
    1) case "$out" in *"guard-comment: FAIL: "*) exit 1 ;; esac ;;
    2) case "$out" in *"guard-comment: ERROR: "*) exit 2 ;; esac ;;
esac
echo "guard-comment: ERROR: awk exited $rc without the verdict line for that exit"
exit 2
