# [99zg] docs/EMBEDDING.md's "Threading and re-entrancy" section names every
# process-global surface two states on two threads can reach, and says how
# each is shared (#1152). The #1414 model-extension removal (#2178) deleted
# the section's whole body and nothing noticed.
#   Row 1: the section has a body, and each declared surface appears in a
#   bullet that says **locked**, **per-thread**, **per-state** or
#   **shared: the host must serialize** and cites an issue (#N).
#   Examined == declared.
#   Row 2: the first identifier of every code span in the section (a span
#   may wrap across lines) is a word in
#   src/*.c or src/*.h, so a renamed symbol or a removed builtin goes red.
# Not claimed: that the prose is true. The section's own references are the
# claim; this pins that the list exists and stays tied to the source.
echo "[99zg] embedding threading surfaces documented (#1152)"
_1152_doc="$TESTS_DIR/../docs/EMBEDDING.md"
_1152_src="$TESTS_DIR/../src"
_1152_section=$(awk '/^## Threading and re-entrancy$/ { f = 1; next }
                     f && /^## / { f = 0 }
                     f' "$_1152_doc")
# One record per bullet: a "- " line plus its indented continuation lines.
_1152_bullets=$(awk '/^ *- / { if (b != "") print b; b = $0; next }
                     /^ +[^ ]/ && b != "" { b = b " " $0; next }
                     { if (b != "") print b; b = "" }
                     END { if (b != "") print b }' <<< "$_1152_section")
_1152_keys='Trace tape
Observer history
arming sets
g_trace_current_line
g_source_provider
module-namespace table
g_random_seeded
SIGPIPE
eigs_set_abort_flag'
_1152_declared=9
_1152_class='[*][*](locked|per-thread|per-state|shared: the host must serialize)[*][*]'
_1152_examined=0; _1152_bad=""
while IFS= read -r _1152_key; do
    _1152_examined=$((_1152_examined + 1))
    _1152_hits=$(grep -F -- "$_1152_key" <<< "$_1152_bullets")
    if [ -z "$_1152_hits" ]; then
        _1152_bad="$_1152_bad; '$_1152_key' is in no bullet"; continue
    fi
    _1152_ok=$(grep -E -- "$_1152_class" <<< "$_1152_hits")
    [ -n "$_1152_ok" ] && _1152_ok=$(grep -E -- '#[0-9]+' <<< "$_1152_ok")
    [ -z "$_1152_ok" ] && _1152_bad="$_1152_bad; '$_1152_key' has no classification with an issue reference"
done <<< "$_1152_keys"
TOTAL=$((TOTAL + 1))
if [ -z "$_1152_section" ]; then
    FAIL=$((FAIL + 1)); echo "  FAIL: docs/EMBEDDING.md 'Threading and re-entrancy' has no body"
elif [ -z "$_1152_bad" ] && [ "$_1152_examined" -eq "$_1152_declared" ]; then
    PASS=$((PASS + 1)); echo "  PASS: each declared surface is listed and classified (examined == declared == $_1152_declared)"
else
    FAIL=$((FAIL + 1))
    echo "  FAIL: threading surfaces (examined=$_1152_examined declared=$_1152_declared)${_1152_bad}"
fi
# Extract with awk, not grep -o (tests rules: grep -o is not portable).
# Every code span counts, not only a bare identifier: the docs write calls
# as `f of [x]`, so the span's first identifier is the name it cites. The
# section is joined into one line first, so a span wrapped across two lines
# is read whole and later backticks keep their partners.
_1152_tokens=$({ tr '\n' ' ' <<< "$_1152_section"; echo; } | awk '{ line = $0
    while (match(line, /`[^`]+`/)) {
        span = substr(line, RSTART + 1, RLENGTH - 2)
        line = substr(line, RSTART + RLENGTH)
        if (match(span, /[A-Za-z_][A-Za-z0-9_]*/)) print substr(span, RSTART, RLENGTH)
    } }' | sort -u)
_1152_names=0; _1152_gone=""
while IFS= read -r _1152_tok; do
    [ -n "$_1152_tok" ] || continue
    _1152_names=$((_1152_names + 1))
    grep -qw -- "$_1152_tok" "$_1152_src"/*.c "$_1152_src"/*.h || _1152_gone="$_1152_gone $_1152_tok"
done <<< "$_1152_tokens"
TOTAL=$((TOTAL + 1))
if [ "$_1152_names" -gt 0 ] && [ -z "$_1152_gone" ]; then
    PASS=$((PASS + 1)); echo "  PASS: every code span's name in the section is still in src/ ($_1152_names names)"
else
    FAIL=$((FAIL + 1)); echo "  FAIL: section names absent from src/ (examined $_1152_names):${_1152_gone:- none examined}"
fi
unset _1152_doc _1152_src _1152_section _1152_bullets _1152_keys _1152_declared _1152_class \
      _1152_examined _1152_bad _1152_key _1152_hits _1152_ok _1152_tokens _1152_names _1152_gone _1152_tok
echo ""
