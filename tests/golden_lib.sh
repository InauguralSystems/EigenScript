#!/bin/bash
# Golden section transcripts and the runner's --bless mode (#1298).
# Sourced by tests/run_all_tests.sh's preamble; defines functions only.
#
# A converted section keeps the expected output of the commands it tests as
# data, not as grep/count assertion code: compiletest's model, where the
# checker is `diff -u` and a change to the expectation is reviewed as an
# ordinary diff of tests/golden/. The harness's tally, exit-status, vacuity
# and skip machinery stays authoritative, so a section still asserts each
# command's exit status (rc_ok / check) and only its OUTPUT moves into data.
#
#     echo "[1/15] Title"
#     golden_begin
#     ./eigenscript ../tests/x.eigs > "$GOLDEN_STEP_OUT" 2> "$GOLDEN_STEP_ERR"; X_RC=$?
#     golden_add "x.eigs"
#     check "x.eigs exit status" "$(rc_ok "$X_RC" "$GOLDEN_STEP_TEXT" && echo ok)" "ok"
#     golden_end
#
# The transcript's identity is the section label the runner's echo seam
# recorded ([1/15] -> key 1_15), so a section cannot compare against another
# section's files. golden_end compares the transcript with
# tests/golden/<key>.stdout and tests/golden/<key>.stderr: one counted row
# per stream; a mismatch prints `diff -u golden actual`, both paths, and keeps
# the actual files.
#
# Normalization is limited to two named rules, and nothing else is rewritten
# (never arbitrary numbers or paths):
#   harness-lines  SECTION_TIME records and plan chunk sentinels are omitted;
#   temp-roots     a temporary directory the section registered with
#                  golden_temp_root is written as <tmp>.
# PASS/FAIL/SKIP text in a command's own output is kept.
#
# Variant key: `golden_begin --by-variant` appends the binary's hosted
# variant, release or server (whether it carries the HTTP extension), to the
# key, for a section whose output differs between them.
#
# Bless: `bash tests/run_all_tests.sh --bless <label>` runs that section
# through the planner (EIGS_SUITE_SECTIONS) with EIGS_GOLDEN_BLESS_DIR set,
# where golden_end writes candidates instead of comparing them (not counted),
# and renames the two candidates over tests/golden/<key>.{stdout,stderr}
# only when the run exited 0, the section executed at least one assertion of
# its own, and the binary is the one the run started with.

# A label the planner can select (no whitespace: EIGS_SUITE_SECTIONS is a
# space-separated list) made of the characters labels use today.
golden_key() {   # golden_key LABEL -> the file name stem (1/15 -> 1_15)
    case "$1" in ''|[-_+/]*|*[!A-Za-z0-9/+_-]*) return 1 ;; esac
    printf '%s\n' "${1//\//_}"
}

golden_row_fail() {   # a harness error in a converted section is a counted FAIL
    TOTAL=$((TOTAL + 1)); FAIL=$((FAIL + 1))
    echo "  FAIL: golden transcript: $*"
}

# The hosted variant, asked of the binary rather than of the build directory,
# so a sanitizer build, a build.sh binary and a make variant answer alike.
golden_variant() {
    local out rc
    [ -n "${GOLDEN_VARIANT:-}" ] && return 0
    out=$("${EIGS:-./eigenscript}" -e 'print of (http_route of ["GET", "/eigs-golden-variant", "v"])' 2>&1); rc=$?
    if [ "$rc" -eq 0 ]; then
        GOLDEN_VARIANT=server
    elif grep -qE 'HTTP capability unavailable|undefined variable' <<< "$out"; then
        GOLDEN_VARIANT=release
    else
        echo "  NOTE: hosted-variant probe answered rc=$rc: $out"
        return 1
    fi
}

golden_begin() {
    local label="${__EIGS_SEC_LABEL:-}" key
    label=${label#\[}; label=${label%\]}
    if [ -n "${GOLDEN_LABEL:-}" ]; then
        golden_row_fail "golden_begin in [$label] while the transcript of [$GOLDEN_LABEL] is open"; return 1
    fi
    key=$(golden_key "$label") || { golden_row_fail "golden_begin outside a section with a well-formed label ('$label')"; return 1; }
    case "${1:-}" in
        '') ;;
        --by-variant)
            golden_variant || { golden_row_fail "[$label] cannot tell this binary's hosted variant"; return 1; }
            key="$key.$GOLDEN_VARIANT" ;;
        *) golden_row_fail "golden_begin: unknown option '$1'"; return 1 ;;
    esac
    GOLDEN_WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs-golden.XXXXXX") || { golden_row_fail "[$label] cannot create a scratch directory"; return 1; }
    GOLDEN_LABEL=$label
    GOLDEN_KEY=$key
    GOLDEN_STEP_OUT="$GOLDEN_WORK/step.out"
    GOLDEN_STEP_ERR="$GOLDEN_WORK/step.err"
    GOLDEN_STEP_TEXT=
    GOLDEN_ROOTS=
    GOLDEN_STEPS=0
    : > "$GOLDEN_WORK/transcript.stdout"; : > "$GOLDEN_WORK/transcript.stderr"
    : > "$GOLDEN_STEP_OUT"; : > "$GOLDEN_STEP_ERR"
}

golden_temp_root() {   # golden_temp_root DIR: DIR is written as <tmp>
    [ -n "${GOLDEN_LABEL:-}" ] || { golden_row_fail "golden_temp_root outside golden_begin"; return 1; }
    [ -n "${1:-}" ] || { golden_row_fail "[$GOLDEN_LABEL] golden_temp_root needs a directory"; return 1; }
    GOLDEN_ROOTS="$GOLDEN_ROOTS$1
"
}

# Append the step files to the transcript under a `## TITLE` line in each
# stream, so every line of the golden is attributable to its command.
golden_add() {
    local stream f
    [ -n "${GOLDEN_LABEL:-}" ] || { golden_row_fail "golden_add outside golden_begin"; return 1; }
    for stream in stdout stderr; do
        if [ "$stream" = stdout ]; then f=$GOLDEN_STEP_OUT; else f=$GOLDEN_STEP_ERR; fi
        {
            printf '## %s\n' "$1"
            cat "$f"
            # Framing, not normalization: a last line without its newline is
            # recorded, so the next title cannot be glued onto it.
            if [ -s "$f" ] && [ "$(tail -c 1 "$f" | wc -l | tr -d ' ')" = 0 ]; then
                printf '\n## (no newline at the end of the output above)\n'
            fi
        } >> "$GOLDEN_WORK/transcript.$stream"
    done
    GOLDEN_STEP_TEXT=$(cat "$GOLDEN_STEP_OUT" "$GOLDEN_STEP_ERR")
    : > "$GOLDEN_STEP_OUT"; : > "$GOLDEN_STEP_ERR"
    GOLDEN_STEPS=$((GOLDEN_STEPS + 1))
}

# The two named normalizations, and only those. Roots arrive through the
# environment (never awk -v, which would process backslashes) and are
# replaced as literal strings, longest first.
golden_normalize() {
    GOLDEN_ROOTS_ENV="$GOLDEN_ROOTS" awk '
        function lit(s, from, to,    out, i) {
            out = ""
            while ((i = index(s, from)) > 0) { out = out substr(s, 1, i - 1) to; s = substr(s, i + length(from)) }
            return out s
        }
        BEGIN {
            n = split(ENVIRON["GOLDEN_ROOTS_ENV"], r, "\n"); m = 0
            for (i = 1; i <= n; i++) if (r[i] != "") root[++m] = r[i]
            for (i = 2; i <= m; i++)
                for (j = i; j > 1 && length(root[j]) > length(root[j - 1]); j--) { t = root[j]; root[j] = root[j - 1]; root[j - 1] = t }
        }
        /^SECTION_TIME: [[][^]]*[]] [0-9]+[.][0-9][0-9]$/ { next }
        /^@@EIGS-CHUNK [0-9]+@@$/ { next }
        { line = $0; for (i = 1; i <= m; i++) line = lit(line, root[i], "<tmp>"); print line }
    ' "$1"
}

golden_end() {
    local stream actual golden keep=0 drc label
    [ -n "${GOLDEN_LABEL:-}" ] || { golden_row_fail "golden_end without golden_begin"; return 1; }
    label=$GOLDEN_LABEL
    if [ "$GOLDEN_STEPS" -eq 0 ]; then
        golden_row_fail "[$label] recorded no command (golden_add was never called)"
    fi
    for stream in stdout stderr; do
        golden_normalize "$GOLDEN_WORK/transcript.$stream" > "$GOLDEN_WORK/$GOLDEN_KEY.$stream"
    done
    if [ -n "${EIGS_GOLDEN_BLESS_DIR:-}" ] && [ "${EIGS_GOLDEN_BLESS_LABEL:-}" = "$label" ]; then
        # Bless run: write the candidates and how many assertions of its own
        # the section executed before its transcript closed. Not counted: a
        # section whose only rows are its goldens has no outcome here, and
        # the bless refuses it.
        for stream in stdout stderr; do
            cp "$GOLDEN_WORK/$GOLDEN_KEY.$stream" "$EIGS_GOLDEN_BLESS_DIR/$GOLDEN_KEY.$stream"
            printf '%s\n' "$GOLDEN_KEY.$stream" >> "$EIGS_GOLDEN_BLESS_DIR/manifest"
        done
        printf 'assertions=%s skipped=%s\n' "$((TOTAL - ${__EIGS_SEC_TOTAL0:-0}))" "$((SKIPPED - ${__EIGS_SEC_SKIPPED0:-0}))" \
            >> "$EIGS_GOLDEN_BLESS_DIR/$GOLDEN_KEY.outcome"
        echo "  BLESS: [$label] candidate $GOLDEN_KEY.stdout and $GOLDEN_KEY.stderr written (not counted)"
    else
        for stream in stdout stderr; do
            actual="$GOLDEN_WORK/$GOLDEN_KEY.$stream"
            golden="$TESTS_DIR/golden/$GOLDEN_KEY.$stream"
            TOTAL=$((TOTAL + 1))
            if [ ! -f "$golden" ]; then
                FAIL=$((FAIL + 1)); keep=1
                echo "  FAIL: [$label] $stream has no golden file tests/golden/$GOLDEN_KEY.$stream"
                echo "    actual:   $actual"
                echo "    to create it: bash tests/run_all_tests.sh --bless $label"
                continue
            fi
            diff -u "$golden" "$actual" > "$GOLDEN_WORK/$stream.diff" 2>&1; drc=$?
            if [ "$drc" -eq 0 ]; then
                PASS=$((PASS + 1))
                echo "  PASS: [$label] $stream matches tests/golden/$GOLDEN_KEY.$stream"
            else
                FAIL=$((FAIL + 1)); keep=1
                if [ "$drc" -eq 1 ]; then
                    echo "  FAIL: [$label] $stream differs from tests/golden/$GOLDEN_KEY.$stream"
                else
                    echo "  FAIL: [$label] $stream could not be compared (diff rc=$drc)"
                fi
                echo "    expected: $golden"
                echo "    actual:   $actual"
                sed 's/^/    /' "$GOLDEN_WORK/$stream.diff"
                echo "    if the new output is right: bash tests/run_all_tests.sh --bless $label"
            fi
        done
    fi
    if [ "$keep" -eq 0 ]; then rm -rf "$GOLDEN_WORK"; fi
    GOLDEN_LABEL= GOLDEN_KEY= GOLDEN_WORK= GOLDEN_ROOTS= GOLDEN_STEP_TEXT=
    return 0
}

# ---- the --bless driver ----------------------------------------------------
golden_binary_id() {   # the binary's content: CRC and size
    cksum < "$1" 2>/dev/null || echo missing
}

golden_snapshot() {   # one "name cksum" line per file directly in DIR
    local f
    for f in "$1"/* "$1"/.[!.]*; do
        [ -f "$f" ] && printf '%s %s\n' "${f##*/}" "$(cksum < "$f")"
    done | LC_ALL=C sort
}

golden_cli() {
    if [ "${1:-}" != --bless ]; then
        echo "run_all_tests.sh: unknown argument '${1:-}': the runner's only argument is --bless <label>;" \
             "choose sections with EIGS_SUITE_SECTIONS, EIGS_SUITE_SHARD or EIGS_SUITE_CHANGED (#1298)" >&2
        return 2
    fi
    if [ "$#" -ne 2 ]; then
        echo "usage: bash tests/run_all_tests.sh --bless <label>   (exactly one section label, e.g. 1/15 or 42a) (#1298)" >&2
        return 2
    fi
    golden_bless "$2"
}

golden_bless() {
    local label="$1" key id chunks crc n v golden_dir work before after changed rc why f
    local id_before id_after
    label=${label#\[}; label=${label%\]}
    key=$(golden_key "$label") || {
        echo "BLESS: refused: section label '$1' cannot name a golden file (letters, digits, '/', '+', '_' and '-', no space; e.g. 1/15 or 42a)" >&2; return 2; }
    for v in EIGS_SUITE_SECTIONS EIGS_SUITE_SHARD EIGS_SUITE_CHANGED; do
        if eval "[ -n \"\${$v+set}\" ]"; then
            echo "BLESS: refused: $v is set; --bless runs exactly one section of its own choosing, unset $v" >&2
            return 2
        fi
    done
    # The label is validated against the planner's own chunk list, the one
    # section grammar the suite has; an exact label match in exactly one chunk.
    chunks=$("$BASH" "$TESTS_DIR/../tools/section_plan.sh" --chunks 2>&1); crc=$?
    if [ "$crc" -ne 0 ]; then
        echo "BLESS: refused: tools/section_plan.sh --chunks failed (rc=$crc):" >&2
        printf '%s\n' "$chunks" | sed 's/^/    /' >&2
        return 1
    fi
    n=$(GOLDEN_WANT="[$label]" awk '/^[0-9]+ [0-9]+/ { for (i = 3; i <= NF; i++) if ($i == ENVIRON["GOLDEN_WANT"]) c++ } END { print c + 0 }' <<< "$chunks")
    if [ "$n" -eq 0 ]; then
        echo "BLESS: refused: no section is labelled [$label] (tools/section_plan.sh --chunks)" >&2
        GOLDEN_WANT="${label%%/*}" awk '/^[0-9]+ [0-9]+/ { for (i = 3; i <= NF; i++) { id = $i; sub(/^[[]/, "", id); sub(/[]\/].*$/, "", id)
            if (id == ENVIRON["GOLDEN_WANT"]) print "    did you mean " $i "?" } }' <<< "$chunks" >&2
        return 2
    fi
    if [ "$n" -gt 1 ]; then
        echo "BLESS: refused: [$label] is ambiguous: $n chunks print it" >&2
        GOLDEN_WANT="[$label]" awk '/^[0-9]+ [0-9]+/ { for (i = 3; i <= NF; i++) if ($i == ENVIRON["GOLDEN_WANT"]) print "    lines " $1 "-" $2 ": " $0 }' <<< "$chunks" >&2
        return 2
    fi
    # Two labels whose keys coincide ([a/b] and [a_b]) would share files.
    n=$(GOLDEN_WANT="$key" awk '/^[0-9]+ [0-9]+/ { for (i = 3; i <= NF; i++) if ($i ~ /^[[][A-Za-z0-9\/+_-]+[]]$/) {
            k = substr($i, 2, length($i) - 2); gsub(/\//, "_", k); if (k == ENVIRON["GOLDEN_WANT"]) c++ } } END { print c + 0 }' <<< "$chunks")
    if [ "$n" -ne 1 ]; then
        echo "BLESS: refused: $n section labels map to the golden key $key (tests/golden/$key.*)" >&2
        return 2
    fi
    id=${label%%/*}
    golden_dir="$TESTS_DIR/golden"
    mkdir -p "$golden_dir" || { echo "BLESS: refused: cannot create $golden_dir" >&2; return 1; }
    # Candidates live beside their targets, so each rename is atomic.
    work=$(mktemp -d "$golden_dir/.bless.XXXXXX") || { echo "BLESS: refused: cannot create a candidate directory" >&2; return 1; }
    # Globals: the trap runs after this function's locals are gone.
    __GOLDEN_BLESS_WORK=$work
    trap 'rm -rf "$__GOLDEN_BLESS_WORK"' EXIT
    trap 'exit 130' INT TERM HUP
    before=$(golden_snapshot "$golden_dir")
    id_before=$(golden_binary_id "$TESTS_DIR/../src/eigenscript")
    echo "BLESS [$label]: running the section through the planner (EIGS_SUITE_SECTIONS=$id)"
    EIGS_GOLDEN_BLESS_DIR="$work" EIGS_GOLDEN_BLESS_LABEL="$label" EIGS_SUITE_SECTIONS="$id" \
        "$BASH" "$TESTS_DIR/run_all_tests.sh"
    rc=$?
    id_after=$(golden_binary_id "$TESTS_DIR/../src/eigenscript")
    why=
    [ "$rc" -eq 0 ] || why="$why
    the section run exited $rc"
    [ "$id_before" = "$id_after" ] || why="$why
    src/eigenscript changed during the run (binary-fingerprint guard): '$id_before' -> '$id_after'"
    # Exactly one transcript, under this label's key (plain or variant-keyed).
    f=; n=0
    if [ -f "$work/manifest" ]; then
        n=$(wc -l < "$work/manifest" | tr -d ' ')
        f=$(sed -n 1p "$work/manifest"); f=${f%.stdout}
    fi
    if [ "$n" != 2 ] || [ "$(cat "$work/manifest")" != "$f.stdout
$f.stderr" ]; then
        why="$why
    section [$label] wrote no golden transcript, or more than one (it is not converted, it skipped, or it closed two)"
    else
        case "$f" in
            "$key"|"$key".release|"$key".server) key=$f ;;
            *) why="$why
    section [$label] wrote a transcript under a key that is not its own: $f" ;;
        esac
        if ! grep -qE '^assertions=[1-9][0-9]* ' "$work/$key.outcome" 2>/dev/null; then
            why="$why
    section [$label] executed no assertion of its own before its transcript closed ($(cat "$work/$key.outcome" 2>/dev/null || echo 'no outcome recorded'))"
        fi
    fi
    if [ -n "$why" ]; then
        echo "BLESS [$label]: refused, nothing written:$why"
        return 1
    fi
    for f in "$key.stdout" "$key.stderr"; do
        if [ ! -f "$golden_dir/$f" ]; then
            echo "BLESS [$label]: tests/golden/$f is new ($(wc -l < "$work/$f" | tr -d ' ') lines)"
        elif cmp -s "$golden_dir/$f" "$work/$f"; then
            echo "BLESS [$label]: tests/golden/$f unchanged"
        else
            echo "BLESS [$label]: tests/golden/$f changes:"
            diff -u "$golden_dir/$f" "$work/$f" | sed 's/^/    /'
        fi
    done
    mv -f "$work/$key.stdout" "$golden_dir/$key.stdout" && mv -f "$work/$key.stderr" "$golden_dir/$key.stderr" || {
        echo "BLESS [$label]: FAILED to rename the candidates into tests/golden/" >&2; return 1; }
    after=$(golden_snapshot "$golden_dir")
    changed=$(LC_ALL=C comm -3 <(printf '%s\n' "$before") <(printf '%s\n' "$after") | awk '{ print $1 }' | LC_ALL=C sort -u)
    while IFS= read -r f; do
        case "$f" in ''|"$key.stdout"|"$key.stderr") ;;
            *) echo "BLESS [$label]: FAILED: tests/golden/$f changed although only $key.stdout and $key.stderr may (scope)" >&2; return 1 ;;
        esac
    done <<< "$changed"
    echo "BLESS [$label]: wrote tests/golden/$key.stdout and tests/golden/$key.stderr; no other golden file changed"
    echo "BLESS [$label]: review with: git diff -- tests/golden/"
    return 0
}
