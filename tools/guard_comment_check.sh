#!/usr/bin/env bash
# #2601: no comment in src/*.c or src/*.h may describe an argument guard as
# raising only under EIGS_STRICT. Since #2502 (fixed by #2510) ARG_GUARD,
# ARG_GUARD_TAPED, ARG_GUARD_PRETAKE, STRICT_REQUIRE and STRICT_LIST_MAX raise
# type_mismatch in every EIGS_STRICT state, and EIGS_STRICT is only the opt-in
# IEEE arithmetic trap. Comments written before that still said "raise under
# strict, unchanged otherwise", and nothing failed when the behaviour moved.
#
# Population: every C comment (block and line) outside string and character
# literals, in the files named under "Files" below, joined to one line,
# lower-cased, with its whitespace squeezed. Each STALE pattern below is
# searched in that text, so a phrase wrapped over two comment lines is still
# found. A hit is reported with its source line and the sentence around it.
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
# Outside a git checkout, or given SRC_DIR, every *.c and *.h there is scanned.
#
# Usage: tools/guard_comment_check.sh [SRC_DIR]    (default: this tree's src)
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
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
if [ $# -eq 0 ] && git -C "$ROOT" rev-parse --git-dir >/dev/null 2>&1; then
    tracked=$(git -C "$ROOT" ls-files -- 'src/*.c' 'src/*.h') || die "git ls-files failed in $ROOT"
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
    while (match(code, "(ARG_GUARD|ARG_GUARD_TAPED|ARG_GUARD_PRETAKE|STRICT_REQUIRE|STRICT_LIST_MAX)[(]")) {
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
            if (lpend && lline == FNR - 1 && code ~ /^[ \t]*$/ && lfull) {
                add(s, FNR)
            } else {
                flush_line_comment()
                start(FNR); add(s, FNR)
                lfull = (code ~ /^[ \t]*$/)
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
    if (stale || unused) { print "guard-comment: FAIL: " stale " stale sentence(s), " unused " unused waiver(s) (#2601: guards raise in every EIGS_STRICT state since #2502)"; exit 1 }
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
