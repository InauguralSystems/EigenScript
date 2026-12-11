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
#     check_program_status "x.eigs exit status" "$X_RC" "$GOLDEN_STEP_TEXT"
#     golden_end
#
# The transcript's identity is the section label the runner's echo seam
# recorded ([1/15] -> key 1_15), so a section cannot compare against another
# section's files. golden_end compares the transcript with
# tests/golden/<key>.stdout and tests/golden/<key>.stderr: one counted row
# per stream; a mismatch prints `diff -u golden actual`, both paths, and keeps
# the actual files.
#
# A transcript must not measure less than the section ran, so each of these
# is a counted FAIL: a transcript golden_begin opened and golden_end never
# closed (the runner's section close calls golden_section_close, and the
# epilogue closes the last section); output left in the step files after the
# last golden_add; a normalizer (awk) that exits nonzero; and a golden_end
# with no golden_add before it.
#
# Normalization is limited to two named rules, and nothing else is rewritten
# (never arbitrary numbers or paths):
#   harness-lines  SECTION_TIME records and plan chunk sentinels are omitted;
#   temp-roots     a temporary directory the section registered with
#                  golden_temp_root is written as <tmp>.
# PASS/FAIL/SKIP text in a command's own output is kept.
#
# A failed check is never expected output: a transcript line that starts with
# FAIL: (after indentation), the suite's failed-check marker, is a counted
# FAIL in either mode, so --bless writes no candidate for it and a golden
# that records one still fails. The section also checks each command's exit
# status. [42a]'s children additionally propagate failed checks as nonzero exits.
#
# A command that declares its population, a `PLAN: N` line, is held to it by
# the suite's one plan predicate, child_plan_ok (tools/child_plan.sh, #2051,
# which the runner's preamble sources): golden_add fails the step unless it
# printed exactly N passed checks and no failed one. A planned check that
# never ran shortens the transcript, and --bless would record the shorter
# transcript as expected output.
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
# its own, the transcript records no failed check and no unmet plan, the
# binary is the one the run started with, and the run changed no file in
# tests/golden/. Otherwise it refuses and writes nothing; if the second rename
# fails, the first target is put back from a kept copy.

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
    GOLDEN_PLAN_FAILS=0
    GOLDEN_BROKEN=0
    GOLDEN_SKIPPED=0
    : > "$GOLDEN_WORK/transcript.stdout"; : > "$GOLDEN_WORK/transcript.stderr"
    : > "$GOLDEN_STEP_OUT"; : > "$GOLDEN_STEP_ERR"
}

# An unavailable product section may compare its availability evidence, but
# matching that data is not a product PASS and cannot authorize a bless.
golden_skip() { GOLDEN_SKIPPED=1; section_skip "$@"; }

golden_availability_key() {
    case "$1" in
        ''|*[!A-Za-z0-9_-]*)
            golden_row_fail "[$GOLDEN_LABEL] invalid availability key '$1'"
            GOLDEN_BROKEN=1; return 1 ;;
    esac
    GOLDEN_KEY="$GOLDEN_KEY.avail-$1"
}

# Renderer pixel proof and audio device are the two reported capability bits.
# nosdl requires a diagnostic from the loader. Other renderer failures carry
# host-dependent SDL text and cannot be blessed.
golden_gfx_key() {   # golden_gfx_key BITS [GFX_OPEN_REASON]
    case "$1" in
        10|11) GOLDEN_KEY="$GOLDEN_KEY.gfx$1" ;;
        nosdl) GOLDEN_KEY="$GOLDEN_KEY.gfx-nosdl" ;;
        00|01)
            golden_row_fail "[$GOLDEN_LABEL] gfx availability $1 has no golden: no renderer opened (${2:-no reason given})"
            GOLDEN_KEY="$GOLDEN_KEY.gfx$1"
            GOLDEN_BROKEN=1 ;;
        *) golden_row_fail "[$GOLDEN_LABEL] invalid gfx availability '$1'"; GOLDEN_BROKEN=1 ;;
    esac
}

# Availability evidence (golden_skip) records no assertion. Only a valid
# transcript may be updated.
golden_update_hint() {   # golden_update_hint <lead> <golden> <actual>
    if [ "${GOLDEN_BROKEN:-0}" -eq 1 ]; then
        echo "    --bless refuses this transcript"
    elif [ "${GOLDEN_SKIPPED:-0}" -eq 1 ]; then
        echo "    this is availability evidence, which --bless refuses (the section ran no assertion of its own)"
        echo "    $1: cp '$3' '$2'"
    else
        echo "    $1: bash tests/run_all_tests.sh --bless $GOLDEN_LABEL"
    fi
}

# --golden-candidate is the bless driver's private step, and the only caller
# passes the work directory it made beside the goldens.
golden_candidate_dir() {   # golden_candidate_dir DIR: a bless work directory
    case "$1" in
        "$TESTS_DIR/golden/.bless."*/*) return 1 ;;
        "$TESTS_DIR/golden/.bless."?*) [ -d "$1" ] ;;
        *) return 1 ;;
    esac
}

golden_temp_root() {   # golden_temp_root DIR: DIR is written as <tmp>
    [ -n "${GOLDEN_LABEL:-}" ] || { golden_row_fail "golden_temp_root outside golden_begin"; return 1; }
    [ -n "${1:-}" ] || { golden_row_fail "[$GOLDEN_LABEL] golden_temp_root needs a directory"; return 1; }
    GOLDEN_ROOTS="$GOLDEN_ROOTS$1
"
}

# Append the step files to the transcript under a `## TITLE` line in each
# stream, so every line of the golden is attributable to its command.
golden_check_markers() {   # TITLE OUTPUT: also for intrinsic gates outside the transcript
    if grep -qE '^[[:space:]]*FAIL:' <<< "$2"; then
        golden_row_fail "[$GOLDEN_LABEL] $1 reported a FAIL: marker"
        GOLDEN_BROKEN=1
    fi
}

golden_check_run() {   # TITLE RC OUTPUT: live programs outside the transcript
    golden_check_markers "$1" "$3"
    check_program_status "$1 exit status" "$2" "$3"
}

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
    # A declared plan is part of the command's verdict: before [42a] was
    # converted, the runner's child_plan_ok row held test_report_reserved.sh
    # to its PLAN, and a check that silently did not run was red.
    if grep -q '^PLAN:' <<< "$GOLDEN_STEP_TEXT" \
       && ! child_plan_ok "$GOLDEN_STEP_TEXT" 0 '^[[:space:]]*PASS:' '^[[:space:]]*FAIL:'; then
        golden_row_fail "[$GOLDEN_LABEL] $1 does not meet its plan: $CHILD_PLAN_ERROR" \
            "(PLAN: ${CHILD_PLAN:-none}, $CHILD_PASS passed, $CHILD_FAIL failed; tools/child_plan.sh)"
        GOLDEN_PLAN_FAILS=$((GOLDEN_PLAN_FAILS + 1))
    fi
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
    local stream actual golden keep=0 drc label broken=${GOLDEN_BROKEN:-0} nrc norm_stdout=0 norm_stderr=0 marks mrc
    [ -n "${GOLDEN_LABEL:-}" ] || { golden_row_fail "golden_end without golden_begin"; return 1; }
    label=$GOLDEN_LABEL
    if [ "$GOLDEN_STEPS" -eq 0 ]; then
        golden_row_fail "[$label] recorded no command (golden_add was never called)"; broken=1
    fi
    # What a command wrote to the step files after the last golden_add is in
    # no transcript; dropping it would compare less than the section ran.
    if [ -s "$GOLDEN_STEP_OUT" ] || [ -s "$GOLDEN_STEP_ERR" ]; then
        golden_row_fail "[$label] output was written to the step files after the last golden_add and is in no transcript" \
            "(stdout $(wc -c < "$GOLDEN_STEP_OUT" | tr -d ' ') bytes, stderr $(wc -c < "$GOLDEN_STEP_ERR" | tr -d ' ') bytes): record it with golden_add"
        broken=1
    fi
    # golden_add counted each unmet plan; a transcript with one is not blessed.
    [ "${GOLDEN_PLAN_FAILS:-0}" -eq 0 ] || broken=1
    # A normalizer that failed wrote nothing trustworthy, even when what it
    # wrote happens to match: that stream is not compared, and not blessed.
    for stream in stdout stderr; do
        golden_normalize "$GOLDEN_WORK/transcript.$stream" > "$GOLDEN_WORK/$GOLDEN_KEY.$stream"; nrc=$?
        if [ "$nrc" -ne 0 ]; then
            if [ "$stream" = stdout ]; then norm_stdout=$nrc; else norm_stderr=$nrc; fi
            broken=1
        fi
    done
    # A failed check a command reports in its own output is a failed check,
    # whatever its exit status: a child that prints FAIL: and exits 0 was
    # blessed as expected output, and a golden that records the line compares
    # equal. The marker is the suite's (a line that starts FAIL:, after
    # indentation); no converted section expects one.
    for stream in stdout stderr; do
        if [ "$stream" = stdout ]; then nrc=$norm_stdout; else nrc=$norm_stderr; fi
        [ "$nrc" -eq 0 ] || continue
        marks=$(grep -n -E '^[[:space:]]*FAIL:' "$GOLDEN_WORK/$GOLDEN_KEY.$stream"); mrc=$?
        if [ "$mrc" -eq 0 ]; then
            golden_row_fail "[$label] $stream records $(wc -l <<< "$marks" | tr -d ' ') failed check(s), so it cannot be expected output" \
                "(transcript lines that start FAIL:; a command reports a failed check through its exit status too):"
            sed 's/^/    /' <<< "$marks"
            broken=1
        elif [ "$mrc" -ne 1 ]; then
            golden_row_fail "[$label] $stream could not be scanned for failed checks (grep rc=$mrc)"
            broken=1
        fi
    done
    if [ -n "${EIGS_GOLDEN_BLESS_DIR:-}" ] && [ "${EIGS_GOLDEN_BLESS_LABEL:-}" = "$label" ] && [ "$broken" -ne 0 ]; then
        # The run exits nonzero on these rows, so the bless refuses; writing
        # no candidate makes the refusal not depend on that alone.
        if [ "$norm_stdout" -ne 0 ] || [ "$norm_stderr" -ne 0 ]; then
            golden_row_fail "[$label] the transcript could not be normalized (awk exited $norm_stdout for stdout, $norm_stderr for stderr)"
        fi
        echo "  BLESS: [$label] no candidate written: the transcript is not trustworthy (see the FAIL above)"
        keep=1
    elif [ -n "${EIGS_GOLDEN_BLESS_DIR:-}" ] && [ "${EIGS_GOLDEN_BLESS_LABEL:-}" = "$label" ]; then
        # Bless run: write the candidates and how many assertions of its own
        # the section executed before its transcript closed. Not counted: a
        # section whose only rows are its goldens has no outcome here, and
        # the bless refuses it.
        for stream in stdout stderr; do
            if ! cp "$GOLDEN_WORK/$GOLDEN_KEY.$stream" "$EIGS_GOLDEN_BLESS_DIR/$GOLDEN_KEY.$stream" ||
               ! printf '%s\n' "$GOLDEN_KEY.$stream" >> "$EIGS_GOLDEN_BLESS_DIR/manifest"; then
                golden_row_fail "[$label] cannot write $stream candidate or manifest"
                broken=1; keep=1
            fi
        done
        if ! printf 'assertions=%s skipped=%s\n' "$((TOTAL - ${__EIGS_SEC_TOTAL0:-0}))" "$((SKIPPED - ${__EIGS_SEC_SKIPPED0:-0}))" \
            >> "$EIGS_GOLDEN_BLESS_DIR/$GOLDEN_KEY.outcome"; then
            golden_row_fail "[$label] cannot write candidate outcome"
            broken=1; keep=1
        fi
        if [ "$broken" -eq 0 ]; then
            echo "  BLESS: [$label] candidate $GOLDEN_KEY.stdout and $GOLDEN_KEY.stderr written (not counted)"
        fi
    else
        for stream in stdout stderr; do
            actual="$GOLDEN_WORK/$GOLDEN_KEY.$stream"
            golden="$TESTS_DIR/golden/$GOLDEN_KEY.$stream"
            TOTAL=$((TOTAL + 1))
            if [ "$stream" = stdout ]; then nrc=$norm_stdout; else nrc=$norm_stderr; fi
            if [ "$nrc" -ne 0 ]; then
                FAIL=$((FAIL + 1)); keep=1
                echo "  FAIL: [$label] $stream could not be normalized (awk exited $nrc); it was not compared with tests/golden/$GOLDEN_KEY.$stream"
                echo "    transcript: $GOLDEN_WORK/transcript.$stream"
                continue
            fi
            if [ ! -f "$golden" ]; then
                FAIL=$((FAIL + 1)); keep=1
                echo "  FAIL: [$label] $stream has no golden file tests/golden/$GOLDEN_KEY.$stream"
                echo "    actual:   $actual"
                golden_update_hint "to create it" "$golden" "$actual"
                continue
            fi
            diff -u "$golden" "$actual" > "$GOLDEN_WORK/$stream.diff" 2>&1; drc=$?
            if [ "$drc" -eq 0 ]; then
                if [ "${GOLDEN_SKIPPED:-0}" -eq 1 ]; then
                    TOTAL=$((TOTAL - 1))
                    echo "  NOTE: [$label] $stream matches availability evidence tests/golden/$GOLDEN_KEY.$stream (not counted)"
                else
                    PASS=$((PASS + 1))
                    echo "  PASS: [$label] $stream matches tests/golden/$GOLDEN_KEY.$stream"
                fi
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
                golden_update_hint "if the new output is right" "$golden" "$actual"
            fi
        done
    fi
    if [ "$keep" -eq 0 ]; then rm -rf "$GOLDEN_WORK"; fi
    golden_reset
    return 0
}

# Forget the open transcript. The step paths are cleared too, so a command
# that still writes to "$GOLDEN_STEP_OUT" fails loudly ('': No such file).
golden_reset() {
    GOLDEN_LABEL= GOLDEN_KEY= GOLDEN_WORK= GOLDEN_ROOTS= GOLDEN_STEP_TEXT=
    GOLDEN_STEP_OUT= GOLDEN_STEP_ERR= GOLDEN_PLAN_FAILS=0
}

# The runner's section close (__eigs_section_close) calls this; the epilogue
# closes the last section the same way. A transcript golden_begin opened and
# golden_end never closed was never compared with its golden files, and a
# section that only looks green because of that is the absent-measurement
# class: it is a counted FAIL in that section.
golden_section_close() {
    [ -n "${GOLDEN_LABEL:-}" ] || return 0
    golden_row_fail "[$GOLDEN_LABEL] golden_begin opened a transcript that golden_end never closed;" \
        "its output was not compared with tests/golden/$GOLDEN_KEY.stdout and .stderr"
    [ -z "${GOLDEN_WORK:-}" ] || rm -rf "$GOLDEN_WORK"
    golden_reset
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
    local label="$1" key id chunks crc n v golden_dir work before mid after changed rc why f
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
        "$BASH" "$TESTS_DIR/run_all_tests.sh" --golden-candidate "$label" "$work"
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
            "$key"|"$key".release|"$key".server|"$key".gfx1[01]|"$key".release.gfx1[01]|"$key".server.gfx1[01]|"$key".gfx-nosdl|"$key".release.gfx-nosdl|"$key".server.gfx-nosdl) key=$f ;;
            "$key".release.avail-*|"$key".server.avail-*)
                case "${f#*.avail-}" in
                    ''|*[!A-Za-z0-9_-]*) why="$why
    section [$label] wrote an invalid availability key: $f" ;;
                    *) key=$f ;;
                esac ;;
            *) why="$why
    section [$label] wrote a transcript under a key that is not its own: $f" ;;
        esac
        # golden_end records the outcome beside the candidate, even for a refused key.
        if [ "$f" = "${f##*/}" ] && ! grep -qE '^assertions=[1-9][0-9]* ' "$work/$f.outcome" 2>/dev/null; then
            why="$why
    section [$label] executed no assertion of its own before its transcript closed ($(cat "$work/$f.outcome" 2>/dev/null || echo 'no outcome recorded'))"
        fi
    fi
    # Scope, checked before anything is written: the section run itself must
    # not have changed tests/golden/ (only this driver writes there).
    mid=$(golden_snapshot "$golden_dir")
    if [ "$mid" != "$before" ]; then
        changed=$(LC_ALL=C comm -3 <(printf '%s\n' "$before") <(printf '%s\n' "$mid") | awk '{ print $1 }' | LC_ALL=C sort -u | tr '\n' ' ')
        why="$why
    tests/golden/ changed during the section run, and only --bless may write it: ${changed% }"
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
    # Each rename is atomic; the pair is not. Keep the files they replace, so
    # a failed second rename puts the first one back and nothing is written.
    for f in "$key.stdout" "$key.stderr"; do
        if [ -f "$golden_dir/$f" ] && ! cp -p "$golden_dir/$f" "$work/orig.$f"; then
            echo "BLESS [$label]: refused, nothing written: cannot keep a copy of tests/golden/$f" >&2; return 1
        fi
    done
    if ! mv -f "$work/$key.stdout" "$golden_dir/$key.stdout"; then
        echo "BLESS [$label]: FAILED, nothing written: cannot rename the stdout candidate into tests/golden/" >&2; return 1
    fi
    if ! mv -f "$work/$key.stderr" "$golden_dir/$key.stderr"; then
        if [ -f "$work/orig.$key.stdout" ]; then
            mv -f "$work/orig.$key.stdout" "$golden_dir/$key.stdout"
        else
            rm -f "$golden_dir/$key.stdout"
        fi && f="nothing written: tests/golden/$key.stdout is restored" \
           || f="tests/golden/$key.stdout was replaced and could NOT be restored; check git diff -- tests/golden/"
        echo "BLESS [$label]: FAILED: cannot rename the stderr candidate into tests/golden/; $f" >&2
        return 1
    fi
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
