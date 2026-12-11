#!/usr/bin/env bash
# tools/phase2_plants.sh [--ref REF] [--selftest] [--only ID[,ID...]] -- #1758: Phase 2's planted
# faults (docs/design/phase2-numbers.md 9.3). A check proves it fires when it
# is written or changed (docs/PRINCIPLES.md 5), so this runs as a
# tools/selftests.txt row keyed on the checks the plants name, never on every
# suite or CI run; `--selftest` is that row's spelling of the same run. Each
# plant:
#   1. copies one built pristine tree (`git archive REF`, default HEAD, no
#      .git, built once) into a scratch tree;
#   2. applies one replacement, refusing unless the original text occurs
#      exactly once before and the planted text after (else BROKEN);
#   3. builds what its named check needs (plain make, one at a time; only
#      what the edit changed is recompiled);
#   4. runs the named check and requires the check's OWN failure line naming
#      the row (keyed on the message, not on a nonzero exit) -> KILLED.
# Then, once per plant, the transverse run (9.3, "deleting its named check's
# assertion must let the plant through"): the same planted tree with the
# check's assertion removed must NOT print that line -> the plant survives
# exactly the deletion of the assertion that names it.
#
# Plants land with their named checks: plant 1 with R1.1 (the C slot test),
# plant 2 with R2.1 (C NaN-writer rows) and R2.4 (program rows under ASan).
# Plant3 joins at R2.3: JSON and store refuse inside their encoders.
# Other MAP-row plants join as their named checks land. The R1.1
# fix round added three instrument plants on the slot test: an integer overflow
# that wraps instead of raising (Part D), and a population scan that writes noise
# to stderr or an unparsed line to stdout (the critic's class); and #1775's
# plant, the missing return that makes the -O0 amalgamation warn.
# R3.1 added eleven observer plants; eight remain. The reveal (#1758, RULING
# R30R-2) reverted Round 3's converged/stable tests (#2407), so three retired
# with them (reverted by the reveal (RULING R30R-2)): Round 3's absolute
# settled tolerance and the incumbent converged band, whose code is gone or is
# now the shipped code, and the SMI exact-flag plant, whose named row reads
# the same with or without the flag under the restored test (the raw swing
# refuses both settled tests; run on #2407's tree: SURVIVED). The
# frozen-answer check tools/observer_oracle/reveal_restored_check.py holds the
# int64 answers (its int-as-doubles plant).
# Each first runs its named MAP check on
# an unmodified archive. The named assertion, four tiers, JIT witness and
# finite control then run on the mutant and its assertion-deleted twin.
# Three design-named oracle messages are also required on the mutant, after
# one pristine oracle control. Reuse that built mutant for its transverse
# assertion deletion; only the check changes, so a second product build is
# neither needed nor allowed to change the artifact under measurement.
# Prints one line per plant and `plants=N killed=N survived=0 broken=0
# transverse=N`; exit 0 only for exactly that, with N > 0. --only ID[,ID...]
# runs the named plants and their controls; a restricted run in which every
# named plant is KILLED prints RESTRICTED and exits 3, never PASS for the full
# population.
# Measured with the shared pristine build (#2378): the whole row took 1,700 s
# cold and serial against its 7,200 s bound (PR #2712), on two cores
# (taskset -c 0,1) of a 4-core 2.1 GHz Xeon cloud container, not on the 2-core
# 4 GB reference box. That container ran tools/enrolment_check.sh --selftest
# 1.8 to 3.6 times faster than the box, at two older trees, and this row has not
# been timed on the box (#2768). On hosted runners the row took 1,285 s to
# 2,310 s over nine runs at 393cab4, 9248dba3 and 7aef7c8e (docs/CI.md, "Gate
# self-tests on change"). CI runs it in a self-test worker of its own (#2580).
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
REF=HEAD
ONLY=""
ANCHORS=0
while [ $# -gt 0 ]; do
    case "$1" in
        --ref)
            [ $# -gt 1 ] || { echo "phase2-plants: FAIL: --ref needs a value"; exit 2; }
            REF="$2"; shift 2 ;;
        --selftest) shift ;;
        --anchors) ANCHORS=1; shift ;;
        --only)
            [ $# -gt 1 ] || { echo "phase2-plants: FAIL: --only needs a plant id"; exit 2; }
            [ -z "$ONLY" ] || { echo "phase2-plants: FAIL: --only may be given once"; exit 2; }
            case "$2" in
                ""|,*|*,|*,,*|*[!A-Za-z0-9,-]*)
                    echo "phase2-plants: FAIL: --only takes plant ids separated by single commas"; exit 2 ;;
            esac
            ONLY_N=0 only_seen=" "
            for only_id in $(printf '%s' "$2" | tr ',' ' '); do
                case "$only_seen" in *" $only_id "*) echo "phase2-plants: FAIL: --only names $only_id twice"; exit 2 ;; esac
                only_seen="$only_seen$only_id "
                case "$only_id" in
                    1|2|3-json|3-store|5|6|7|overflow-wrap|stderr-noise|stdout-noise|return-type|\
                    r31-zero-floor|r31-jit-inline-double|\
                    r31-nan-diverging|r31-inf-sign|r31-improving-incumbent|\
                    r31-nan-report|r31-where-entropy|r31-how-infinite|\
                    r312-stall-quiet|r312-stall-nonfinite|r312-stall-diverging|\
                    r314-stall-oscillating|r314-stall-nonfinite-order|\
                    r317-stall-window-current|r317-stall-window-extent|r317-stall-step-overflow|\
                    r318-stall-window-index|r319-stall-window-newest|\
                    r32-cfg-legacy-five|r32-cfg-at-least-four|r32-cfg-at-most-four|\
                    r32-cfg-binding|r32-cfg-window-base|r32-cfg-drop-dh-zero|\
                    r32-cfg-drop-dh-small|r32-cfg-drop-window|r32-cfg-drop-scale|\
                    r323-start-dh-zero|r323-start-dh-small|r323-start-scale|\
                    r323-positive-dh-zero|r323-window-max|r323-window-narrow|\
                    r323-scale-token|r323-entropy-converged-low|r323-entropy-converged-high|\
                    r323-entropy-stable-low|r323-entropy-stable-high|\
                    r324-guard-dh-zero|r324-keyword-blank|r324-count-blank|\
                    r324-entropy-converged-tight|r324-entropy-stable-tight|\
                    r324-report-partial|\
                    r325-entropy-converged-float|r325-entropy-stable-float|\
                    r326-entropy-converged-strict|r326-entropy-stable-strict|\
                    r326-entropy-field|r326-record-position|r326-record-stream|\
                    r327-refuse-count-table|r327-refuse-parse-table|\
                    r327-refuse-range-table|r327-record-next) ONLY_N=$((ONLY_N + 1)) ;;
                    *) echo "phase2-plants: FAIL: unknown plant id $only_id"; exit 2 ;;
                esac
            done
            ONLY="$2"
            shift 2 ;;
        *) echo "phase2-plants: FAIL: unknown argument $1"; exit 2 ;;
    esac
done
only() { [ -z "$ONLY" ] || case ",$ONLY," in *",$1,"*) true ;; *) false ;; esac; }
TMO=""
if command -v timeout >/dev/null 2>&1; then TMO="timeout 1500"
elif command -v gtimeout >/dev/null 2>&1; then TMO="gtimeout 1500"; fi
WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs-phase2-plants.XXXXXX") || { echo "phase2-plants: FAIL: mktemp"; exit 2; }
VERDICT_DONE=0
# A run that ends without its verdict line is a FAIL, named with the command
# it was running (the #988 rule).
trap 'rc=$?; [ "$VERDICT_DONE" = 1 ] || echo "phase2-plants: FAIL: exited ($rc) before a verdict, at: $BASH_COMMAND"; rm -rf "$WORK"' EXIT

# anchor_one PLANT FILE TEXT: queue one plant anchor without modifying it.  One
# Python process checks the complete manifest after the normal registration
# path has visited every plant; starting one interpreter per anchor is too slow
# on the macOS self-test workers.
ANCHOR_MANIFEST="$WORK/anchors"
mkdir -p "$ANCHOR_MANIFEST"
anchor_serial=0
anchor_one() {
    anchor_serial=$((anchor_serial + 1))
    printf '%s\n%s\n' "$1" "$2" > "$ANCHOR_MANIFEST/$anchor_serial.meta"
    printf '%s' "$3" > "$ANCHOR_MANIFEST/$anchor_serial.old"
}

# replace FILE OLD NEW: exactly one OLD before, NEW present after.
replace() {
    if [ "$ANCHORS" -eq 1 ]; then
        anchor_one "$ANCHOR_ID" "$1" "$2"
        case "$1" in
            "$ROOT"/*) printf 'plant-anchor-target: %s\n' "${1#"$ROOT"/}" ;;
            *) printf 'plant-anchor-target: %s\n' "$1" ;;
        esac
        return 0
    fi
    python3 -W error - "$1" "$2" "$3" <<'PY'
import sys
path, old, new = sys.argv[1], sys.argv[2], sys.argv[3]
with open(path, encoding='utf-8') as f:
    text = f.read()
n = text.count(old)
if n != 1:
    print('replace: %s: the original occurs %d times, want exactly 1' % (path, n))
    sys.exit(1)
text = text.replace(old, new)
if new not in text:
    print('replace: %s: the planted text is absent after the replacement' % path)
    sys.exit(1)
with open(path, 'w', encoding='utf-8') as f:
    f.write(text)
PY
}

plants=0; killed=0; survived=0; broken=0; transverse=0; available=0; observer_green=0
oracle_red=0; oracle_green=0
EXPECTED_ORACLE=3
stall_plants=0; stall_killed=0; stall_survived=0; stall_broken=0; stall_green=0; stall_available=0
EXPECTED_STALL=10
ocfg_plants=0; ocfg_killed=0; ocfg_survived=0; ocfg_broken=0; ocfg_green=0; ocfg_transverse=0; ocfg_available=0
EXPECTED_OCFG=37
PRISTINE="$WORK/observer-pristine"
EXPECTED_PLANTS=19
# Every plant tree starts as a copy of one built pristine tree (#2378, #2580).
# Before, the core and stall plants each archived REF into a tree of their own
# and built it from nothing, one at a time; the observer greens shared one
# archived tree, each observer transverse reused its plant's tree, and the 37
# ocfg plants shared one tree whose first plant paid the full build. That was
# about thirty serial full release builds, plus the slot-test amalgamation
# compiles and plant 2's ASan builds, which every tree still compiles for its
# check (#2378 measured the whole row at 7,205 s, cut off, on the cold 2-core
# 4 GB box; #2580 at 3,123 s of the hosted all-rows job's 4,634). A copy keeps
# the objects and their mtimes, the plant's edit is newer than its object, and
# the Makefile's dependency files name sources relatively, so make rebuilds the
# edited file and what includes it, and nothing else. A plant whose edit did
# not reach its product would read as SURVIVED, which the pinned counts fail.
# The pristine build's verdict is kept: once it fails or warns, every later
# call fails too without building again, so every plant that needs the tree is
# BROKEN; a second make would find nothing to rebuild, print no warning and
# pass a tree that was refused.
PRISTINE_STATE=unbuilt
pristine_tree() {   # archive REF into $PRISTINE and build it, once
    case "$PRISTINE_STATE" in
        built) return 0 ;;
        failed) echo "  the pristine build failed earlier (above)"; return 1 ;;
    esac
    PRISTINE_STATE=failed
    if [ ! -d "$PRISTINE" ]; then
        mkdir -p "$PRISTINE"
        if ! git -C "$ROOT" archive "$REF" | tar -x -C "$PRISTINE"; then echo "  archive of $REF failed"; return 1; fi
    fi
    local log="$WORK/pristine-build.log" rc
    (cd "$PRISTINE" && env -u MAKEFLAGS -u MFLAGS $TMO make) > "$log" 2>&1
    rc=$?
    if [ "$rc" -ne 0 ] || grep -q 'warning:' "$log"; then
        # Its diagnostics, not its last compile lines: the log goes with $WORK. The tail only
        # when it has none (a timeout, or a failure that prints neither word).
        echo "  the pristine build did not finish warning-free (rc=$rc):"
        if grep -qE 'warning:|error:' "$log"; then grep -n -B2 -A3 -E 'warning:|error:' "$log" | head -60
        else tail -20 "$log"; fi | sed 's/^/    | /'
        return 1
    fi
    PRISTINE_STATE=built
}
seed_tree() {   # seed_tree DIR: DIR becomes a copy of the built pristine tree
    pristine_tree || return 1
    mkdir -p "$1" && cp -a "$PRISTINE/." "$1/" || { echo "  copying the pristine tree to $1 failed"; return 1; }
}
EXPECTED_OBSERVER=8

# One registered concept has two production sites. The second edit
# retains the same exactly-once anchor requirement as the primary edit.
observer_second_edit() {
    case "$1" in
        r31-inf-sign)
            if [ "$ANCHORS" -eq 1 ]; then
                anchor_one "$1 (second edit)" "$2/src/eigenscript.c" \
                    '    if (isinf(s->last_value)) return !obs_num_opposite_inf(s);'
            else
                replace "$2/src/eigenscript.c" \
                    '    if (isinf(s->last_value)) return !obs_num_opposite_inf(s);' \
                    '    if (isinf(s->last_value)) return 1; /* PLANT: no polarity rule */'
            fi ;;
    esac
}

observer_red_complete() {
    [ "$1" != r31-improving-incumbent ] || {
        grep -q '^observer-map: FAIL O2.report-noisy-loss tier=' "$2" &&
        grep -q '^observer-map: FAIL O2.noisy-loss-improving-count tier=' "$2"
    }
}

# The design names these literal oracle keys in addition to each MAP row.
# The frozen score/floor/labels/declarations are never edited by this half.
# Build the anchor from the Git checkout, not the deliberately .git-free
# mutant archive. As in ci_lane.sh, score.py's own rc1 is a verdict failure;
# rc2, a timeout or a build failure is not a killed plant.
observer_oracle_key() {
    case "$1" in
        r31-zero-floor) echo 'int64_count@10 diverging' ;;
        r31-nan-diverging) echo 'ieee_nan@3 diverging' ;;
        r31-inf-sign) echo 'ieee_inf_alternating@20 oscillating' ;;
    esac
}

observer_oracle() {
    local id="$1" mode="$2" dir="$3" key log rc
    key=$(observer_oracle_key "$id")
    [ -n "$key" ] || return 0
    [ "$mode" != transverse ] || return 0
    if [ "$mode" = green ] && [ "$oracle_green" -ne 0 ]; then return 0; fi
    log="$WORK/$id-$mode-oracle.log"
    if [ "$mode" = green ]; then
        (cd "$ROOT" && $TMO make observer-anchor) > "$log" 2>&1
        rc=$?
        if [ "$rc" -ne 0 ]; then
            echo "  $id: pristine anchor setup failed (rc=$rc):"
            tail -30 "$log" | sed 's/^/    | /'
            return 1
        fi
    else
        : > "$log"
    fi
    (cd "$dir" && $TMO python3 tools/observer_oracle/score.py src/eigenscript \
        --floor tools/observer_oracle/floor.json --expect ieee,int64 \
        --declared tests/phase2/oracle_expect.txt) >> "$log" 2>&1
    rc=$?
    if [ "$mode" = green ]; then
        if [ "$rc" -ne 0 ] || ! grep -qxF 'floor: 1872 verdicts checked, 0 lost' "$log" ||
           grep -q 'CAPABILITY WRONG' "$log"; then
            echo "  $id: unplanted oracle failed (rc=$rc):"
            tail -30 "$log" | sed 's/^/    | /'
            return 1
        fi
        oracle_green=$((oracle_green + 1))
        echo '    unplanted oracle: floor: 1872 verdicts checked, 0 lost; CAPABILITY WRONG=0'
    else
        local pattern="^  CAPABILITY WRONG [^ ]+ $key: expected=(true|false)$"
        if [ "$rc" -ne 1 ] || ! grep -Eq "$pattern" "$log" ||
           grep -q 'warning:\|build: \|DRIVER_TIMEOUT' "$log"; then
            echo "  $id: oracle did not give its named capability failure (rc=$rc):"
            tail -30 "$log" | sed 's/^/    | /'
            return 1
        fi
        oracle_red=$((oracle_red + 1))
        grep -E "$pattern" "$log" | head -3 | sed 's/^/    oracle red: /'
        echo "    oracle $id: named=$key rc=$rc RED"
    fi
}

# run_plant ID FILE OLD NEW CHECK_FILE CHECK_OLD CHECK_NEW FAIL_RE CHECK_CMD...
run_plant() {
    local id="$1" file="$2" old="$3" new="$4" cfile="$5" cold="$6" cnew="$7" re="$8"
    shift 8
    available=$((available + 1))
    only "$id" || return 0
    plants=$((plants + 1))
    if [ "$ANCHORS" -eq 1 ]; then
        if ! anchor_one "$id" "$ROOT/$file" "$old"; then broken=$((broken + 1)); fi
        observer_second_edit "$id" "$ROOT" || broken=$((broken + 1))
        printf 'plant-anchor-target: %s\n' "$file"
        return 0
    fi
    local verdict="" trans="" observer=0 modes="plant transverse"
    case "$id" in
        r31-*) observer=1; modes="green plant transverse" ;;
        5|6|7) modes="green plant transverse" ;;
    esac
    for mode in $modes; do
        local dir="$WORK/$id-$mode" fresh=1
        # Observer greens share the pristine tree, and ask pristine_tree for it
        # every time, so a refused pristine build fails each of them. A
        # transverse check reuses its already measured mutant: only the
        # assertion is removed.
        if [ "$observer" -eq 1 ]; then
            if [ "$mode" = green ]; then
                dir="$PRISTINE"
            elif [ "$mode" = transverse ]; then
                dir="$WORK/$id-plant"; fresh=0
            fi
        fi
        if [ "$fresh" -eq 1 ]; then
            if [ "$dir" = "$PRISTINE" ]; then pristine_tree || { verdict=BROKEN; echo "  $id: no pristine tree"; break; }
            elif ! seed_tree "$dir"; then verdict=BROKEN; echo "  $id: no plant tree"; break; fi
            if [ "$mode" != green ]; then
                if ! replace "$dir/$file" "$old" "$new"; then verdict=BROKEN; break; fi
                if ! observer_second_edit "$id" "$dir"; then verdict=BROKEN; break; fi
            fi
        fi
        if [ "$mode" = transverse ] && ! replace "$dir/$cfile" "$cold" "$cnew"; then trans=BROKEN; break; fi
        # Plant2 has two named halves. Delete its program assertion after the
        # child returns too: a corrupted HEAP payload may crash before any
        # language assertion. Keep all 15 children and finite controls live.
        if [ "$mode" = transverse ] && [ "$id" = 2 ] && ! replace \
            "$dir/tests/phase2/nan_payload_map_check.py" \
            '                if not payload_matched:' \
            '                if False and not payload_matched:'; then trans=BROKEN; break; fi
        local log="$WORK/$id-$mode.log"
        (cd "$dir" && $TMO "$@") > "$log" 2> "$log.err"
        local rc=$?
        if [ -s "$log.err" ]; then      # the check's own stderr: unexpected, shown, BROKEN
            sed 's/^/    check stderr: /' "$log.err"
            [ "$mode" = plant ] && verdict=BROKEN || trans=BROKEN
            break
        fi
        if [ "$mode" = green ]; then
            if [ "$rc" -ne 0 ] || ! grep -Eq '^(observer-map|phase2-row): PASS ' "$log"; then
                verdict=BROKEN; echo "  $id: unplanted named check did not pass (rc=$rc):"; tail -20 "$log" | sed 's/^/    | /'; break
            fi
            [ "$observer" -eq 0 ] || observer_green=$((observer_green + 1))
            tail -1 "$log" | sed 's/^/    unplanted: /'
            if ! observer_oracle "$id" "$mode" "$dir"; then verdict=BROKEN; break; fi
        elif [ "$mode" = plant ]; then
            if [ "$rc" -eq 124 ] || grep -q 'build: \|make phase2-slot-test exited\|^writer-map: BROKEN\|^nan-payload-map: BROKEN\|^observer-map: BROKEN' "$log"; then
                verdict=BROKEN; echo "  $id: the check did not complete (rc=$rc):"; tail -20 "$log" | sed 's/^/    | /'
            elif [ "$observer" -eq 1 ] && [ "$rc" -ne 1 ]; then
                verdict=SURVIVED; echo "  $id: named row assertion did not return rc=1 (rc=$rc)"
            elif grep -Eq "$re" "$log" && { [ "$id" != 2 ] || { \
                grep -q '^nan-payload-map: FAIL N12.nan-payload-tags payload=' "$log" && \
                grep -qxF 'nan-payload-map: row=N12.nan-payload-tags payloads=5 tiers=3 examined=15 failures=15 controls=3 control_failures=0 timeouts=0' "$log"; }; } && observer_red_complete "$id" "$log"; then verdict=KILLED
            else verdict=SURVIVED; echo "  $id: no failure line matching /$re/ (rc=$rc):"; tail -20 "$log" | sed 's/^/    | /'; fi
            grep -E "$re" "$log" | head -3 | sed 's/^/    red: /'
            if [ "$id" = 2 ]; then
                grep '^nan-payload-map: FAIL N12.nan-payload-tags payload=' "$log" | head -3 | sed 's/^/    program red: /'
                grep '^nan-payload-map: row=' "$log" | sed 's/^/    program counts: /'
            fi
            [ "$verdict" = KILLED ] || break
            if ! observer_oracle "$id" "$mode" "$dir"; then verdict=BROKEN; break; fi
        else
            if grep -Eq "$re" "$log"; then trans=NOT-TRANSVERSE; echo "  $id: the line still fired with its assertion deleted"
            elif [ "$rc" -ne 0 ] || grep -q 'build: \|make phase2-slot-test exited\|^writer-map: BROKEN\|^nan-payload-map: BROKEN\|^observer-map: BROKEN' "$log"; then
                trans=BROKEN; echo "  $id: assertion-deleted check did not complete cleanly (rc=$rc)"
            elif [ "$observer" -eq 1 ] && ! grep -Eq '^observer-map: PASS .*mismatches=[1-9][0-9]* ' "$log"; then
                trans=BROKEN; echo "  $id: assertion-deleted observer check lost its live mismatch"
            else trans=TRANSVERSE; fi
            tail -2 "$log" | sed 's/^/    assertion deleted: /'
        fi
    done
    case "$verdict" in
        KILLED) killed=$((killed + 1)) ;;
        SURVIVED) survived=$((survived + 1)) ;;
        *) broken=$((broken + 1)); verdict=BROKEN ;;
    esac
    [ "$trans" = TRANSVERSE ] && transverse=$((transverse + 1))
    echo "plant $id: $verdict transverse=${trans:-not-run}"
}

# Run one MAP row against one freshly built binary, in the tiers its header
# names, or in all four. It runs a row the way tools/phase2_check.py does
# (its TIERS, TIER_ENV and run()): no EIGS_ variable of the caller, then the
# tier's own; the row's output against its .out file. The full checker also
# needs the historical tag and the whole MAP, which a plant has no use for.
phase2_named_row() {
    local row="$1" bin="$PWD/src/eigenscript"
    make -s >/dev/null || return 2
    python3 -W error tools/phase2_check.py --row "$row" "$bin"
}
export -f phase2_named_row

# Plant 1 (9.3): an int that fits inline stored boxed. slot_from_int, the one
# int writer, skips the small-int rule and allocates a real VAL_INT box.
# A heap tag on the integer bits is an invalid pointer, not this plant: it
# also crashes unrelated VM/container checks after Part C's assertion is
# deleted, so cannot prove that the small-int assertion is transverse.
# Named check: the C slot test's slot_from_int rows (Part C).
run_plant 1 src/value_slot.h \
    'EigsSlot s; s.u = TAG_SMI | ((uint64_t)i & SLOT_PAYLOAD_MASK); return s;' \
    'return slot_from_heap(make_int(i));' \
    tests/phase2/slot_layer.c \
    '        if (s.u != smi(v).u)' \
    '        if (0)' \
    '^slot-layer-test: FAIL slot_from_int\(0\): bits 0x' \
    bash tests/phase2/slot_layer.sh release

# Plant 2 (R2.1/R2.4, design 9.3): preserve the incoming double bits,
# bypassing the single writer's canonical branch. Part F must report the
# HEAP-spelling payload's SIGSEGV from slot_incref, reproducing #1746.
# The real N12 program row also runs under ASan: five payloads isolated in
# three tiers, so one crash cannot skip another payload. Transverse deletes
# the C NaN assertion and the program's returned-result assertion; all C
# children/non-NaN controls and the three finite program controls remain.
run_plant 2 src/value_slot.h \
    '    if ((s.u & 0x7FFFFFFFFFFFFFFFULL) > 0x7FF0000000000000ULL)
        s.u = 0x7FF8000000000000ULL;' \
    '    /* PLANT 2: raw NaN bits bypass canonicalization. */' \
    tests/phase2/slot_layer.c \
    '        if (strcmp(got, want) != 0)
            FAILF("N12.nan-payload-tags' \
    '        if (!nan && strcmp(got, want) != 0)
            FAILF("N12.nan-payload-tags' \
    '^slot-layer-test: FAIL N12.nan-payload-tags slot_from_f64\(fffb000000001000\): got X:signal 11:' \
    bash -c 'slot_rc=0; bash tests/phase2/slot_layer.sh release || slot_rc=$?; map_rc=0; python3 -W error tests/phase2/nan_payload_map_check.py || map_rc=$?; [ "$slot_rc" -eq 0 ] && [ "$map_rc" -eq 0 ]'

# Plant 3 (R2.3, design 9.3): delete only the encoder's finite refusal.
# The public JSON row is an R23-1 invariant on the accepted parent, but the
# encoder now owns its error: removing that refusal must expose accepted inf.
# Transverse deletes this named row's assertion, not the row or its controls.
run_plant 3-json src/builtins.c \
    '            if (!isfinite(n)) {
                rt_error(EK_VALUE, 0, "eigs_json_encode_value: expected a finite number");
                return -1;
            }' \
    '            /* PLANT 3-json: accept non-finite numeric JSON text. */' \
    tests/phase2/writer_map_check.py \
    "            if row == 'N13.json-refuses-inf' and not matched:" \
    "            if False and row == 'N13.json-refuses-inf' and not matched:" \
    '^writer-map: FAIL N13\.json-refuses-inf tier=' \
    python3 -W error tests/phase2/writer_map_check.py N13.json-refuses-inf

# All store scalar/slot/buffer arms use this encoder helper. Its deletion
# accepts the actual MAP NaN record; no unrelated I/O or parser fault is added.
run_plant 3-store src/ext_store.c \
    '    if (!isfinite(d)) {
        rt_error(EK_VALUE, 0, "store: cannot encode a non-finite number");
        return -1;
    }' \
    '    /* PLANT 3-store: accept non-finite stored numeric text. */' \
    tests/phase2/writer_map_check.py \
    "            if row == 'N13.store-refuses-nan' and not matched:" \
    "            if False and row == 'N13.store-refuses-nan' and not matched:" \
    '^writer-map: FAIL N13\.store-refuses-nan tier=' \
    python3 -W error tests/phase2/writer_map_check.py N13.store-refuses-nan

# R1.3 N3/(A): overflow must raise, never return the wrapped int64 result.
# The builtin computes the wrapped bits through __builtin_*_overflow; dropping
# the checked raise therefore reproduces the exact fault the row promises.
# Named check: the slot test's Part D overflow_add row, with a float control.
run_plant overflow-wrap src/vm.c \
    '    if (overflow) {' \
    '    if (overflow && 0) {   /* PLANT: return the wrapped int64 result */' \
    tests/phase2/slot_layer.c \
    '        if (strcmp(got, "ran") != 0 || strcmp(pre, want) != 0) {' \
    '        if (0) {' \
    "^slot-layer-test: FAIL arm overflow_add with an int: got " \
    bash tests/phase2/slot_layer.sh release

# Plant 5: unary negation wraps INT64_MIN instead of reporting overflow.
run_plant 5 src/vm.c \
    '        if (i == INT64_MIN) { rt_error(EK_VALUE, op_line(), "integer overflow in unary '\''-'\''"); return slot_null(); }
        return slot_from_int(-i);' \
    '        return slot_from_int((int64_t)(0ULL - (uint64_t)i)); /* PLANT 5: wrap INT64_MIN */' \
    tests/phase2/rows/N4b.neg-min-raises.out \
    '["value", true]' \
    '-9223372036854775808' \
    '^phase2-row: FAIL N4b\.neg-min-raises tier=' \
    bash -c 'phase2_named_row "$1"' phase2-row N4b.neg-min-raises

# Plant 6: misclassify the exactly integral float 3.0 as an integer.
run_plant 6 src/builtins.c \
    '    if (arg && arg->type == VAL_FLOAT) return make_str("float");' \
    '    if (arg && arg->type == VAL_FLOAT) return make_str(VAL_F64_RAW(arg) == 3.0 ? "int" : "float"); /* PLANT 6 */' \
    tests/phase2/rows/N7.num-type-float.out \
    '["float", "float", "float", "float"]' \
    '["int", "float", "float", "float"]' \
    '^phase2-row: FAIL N7\.num-type-float tier=' \
    bash -c 'phase2_named_row "$1"' phase2-row N7.num-type-float

# Plant 7: admit the obsolete format-6 tape in replay_vline_ok.
run_plant 7 src/trace.c \
    '    if (fmt != TRACE_FORMAT_VERSION) {' \
    '    if (fmt != TRACE_FORMAT_VERSION && fmt != 6) { /* PLANT 7: accept v6 */' \
    tests/phase2/rows/T1.v6-refused.sh \
    'if [ "$rc" -eq 0 ]; then
    printf '\''v6 accepted\n'\''
    exit 1
fi' \
    'if [ "$rc" -eq 0 ]; then
    printf '\''rc!=0 names-6\n'\''
    exit 0
fi' \
    '^phase2-row: FAIL T1\.v6-refused tier=' \
    bash -c 'phase2_named_row "$1"' phase2-row T1.v6-refused

# The critic's class: a population scan whose diagnostics reach the parser.
# Named checks: the runner's stderr refusal, and its grammar whitelist.
run_plant stderr-noise tools/phase2_inventory.py \
    "    out, bad = [], []
    for (rel, k), (cls, c) in sorted(slots.items()):" \
    "    print('phase2-plant: noise on stderr', file=sys.stderr)
    out, bad = [], []
    for (rel, k), (cls, c) in sorted(slots.items()):" \
    tests/phase2/slot_layer.sh \
    'show_stderr "$TMP/pop.err" "the population scan"' \
    ':' \
    "^slot-layer: FAIL: the population scan wrote to stderr" \
    bash tests/phase2/slot_layer.sh release
run_plant stdout-noise tools/phase2_inventory.py \
    "    out, bad = [], []
    for (rel, k), (cls, c) in sorted(slots.items()):" \
    "    print('phase2-plant: an unparsed line')
    out, bad = [], []
    for (rel, k), (cls, c) in sorted(slots.items()):" \
    tests/phase2/slot_layer.sh \
    'if [ -s "$TMP/pop.bad" ]; then' \
    'if false; then' \
    "^slot-layer: FAIL: the population scan printed lines outside its grammar" \
    bash tests/phase2/slot_layer.sh release

# #1775: the missing return comes back. -O0 does not fold ARG_GUARD's
# constant test, so the amalgamation warns (-Wreturn-type). Named check: the
# runner's build-warning refusal.
run_plant return-type src/builtins_tensor.c \
    "    return make_null();   /* unreachable: the guard above always returns, but
                           * -O0 does not fold its constant test (#1775) */
" \
    "" \
    tests/phase2/slot_layer.sh \
    "if grep -q 'warning:' \"\$TMP/build.txt\"; then" \
    'if false; then' \
    "^slot-layer: FAIL: the slot test build printed [0-9]+ warning" \
    bash tests/phase2/slot_layer.sh release

# R3.1's named checks reuse the MAP runner/transcripts. The transverse copy
# disables only the selected rows' comparison: all four runs, the fn-stop
# witness and the independent finite control still execute.
run_observer_plant() {
    local id="$1" file="$2" old="$3" new="$4"
    shift 4
    local row_re=${1//./\\.}
    run_plant "$id" "$file" "$old" "$new" \
        tests/phase2/observer_map_check.py \
        '                if not matched:' \
        '                if False and not matched:' \
        "^observer-map: FAIL $row_re tier=" \
        python3 -W error tests/phase2/observer_map_check.py "$@"
}

run_observer_plant r31-zero-floor src/eigenscript.c \
    '    return observer_slot_all_exact(s) ? 0.0
        : 4.0 * DBL_EPSILON * (1.0 + fabs(s->last_value));' \
    '    (void)observer_slot_all_exact; /* PLANT: keep the helper referenced */
    return 4.0 * DBL_EPSILON * (1.0 + fabs(s->last_value));' \
    O2.int-down-counter-2p53

# Reproduce the former inline double writer at its JIT-only private sample
# site. The shared recorder still maintains the new authoritative W+1
# inputs/D2 scalars, but receives the rounded float and writes no exact flag.
# Copying only the old two ring stores would instead leave the W+1 inputs
# empty and fail on a different defect than the registered double writer.
run_observer_plant r31-jit-inline-double src/vm_jit.c \
    '    observer_slot_record_num(s, value);
    s->used = 1;
}' \
    '    observer_slot_record_num(s, slot_from_f64(eigs_slot_float(value, __func__)));
    s->used = 1;
}' \
    O1.unobserved-jit-sample

run_observer_plant r31-nan-diverging src/eigenscript.c \
    'static int obs_num_diverging(const ObserverSlot *s) {
    if (isnan(s->last_value)) return 0;' \
    'static int obs_num_diverging(const ObserverSlot *s) {
    if (isnan(s->last_value)) return 1; /* PLANT: R2.2 non-finite veto */' \
    O2.nan-all-false

# Removing the polarity rule restores the old infinity result in both
# predicates; observer_second_edit changes diverging's matching site.
run_observer_plant r31-inf-sign src/eigenscript.c \
    '    if (isinf(s->last_value)) return obs_num_opposite_inf(s);' \
    '    if (isinf(s->last_value)) { (void)obs_num_opposite_inf; return 0; } /* PLANT */' \
    O2.inf-alternating-oscillates

run_observer_plant r31-improving-incumbent src/eigenscript.c \
    'static int obs_num_improving(const ObserverSlot *s) {' \
    'static int obs_num_improving(const ObserverSlot *s) {
    { /* PLANT: incumbent contraction band */
        if (observer_slot_nonfinite(s)) return 0;
        size_t cnt = obs_v_count(s);
        if (cnt < 4) return 0;
        int all_zero, all_small;
        obs_num_flags(s, &all_zero, &all_small);
        if (all_zero || obs_num_oscillating(s)) return 0;
        double first = observer_slot_vr_get(s, 0);
        if (first >= 0.0) return 0;
        for (size_t i = 1; i < cnt; i++)
            if (observer_slot_vr_get(s, i) * first <= 0.0) return 0;
        const double CONTRACT = 0.7;
        double floor_eps = 4.0 * DBL_EPSILON * (1.0 + fabs(s->last_value));
        size_t half = cnt / 2;
        double recent = 0.0, older = 0.0, recent_max = 0.0, older_max = 0.0;
        for (size_t i = 0; i < half; i++) {
            double m = fabs(observer_slot_vr_get(s, i));
            recent += m;
            if (m > recent_max) recent_max = m;
        }
        for (size_t i = half; i < cnt; i++) {
            double m = fabs(observer_slot_vr_get(s, i));
            older += m;
            if (m > older_max) older_max = m;
        }
        recent /= (double)half;
        older /= (double)(cnt - half);
        if (older <= floor_eps || recent <= floor_eps) return 0;
        return recent <= older * CONTRACT && recent_max <= older_max * CONTRACT;
    }' \
    O2.report-noisy-loss O2.noisy-loss-improving-count

run_observer_plant r31-nan-report src/eigenscript.c \
    '    if (isnan(s->last_value)) return "undefined";' \
    '    if (isnan(s->last_value)) return "moving";' \
    O2.nan-report-undefined

run_observer_plant r31-where-entropy src/eigenscript.c \
    '    if (kind == 3) return observer_number_slot(s->where);' \
    '    if (kind == 3) return slot_from_f64(entropy_of_num(s->where.value));' \
    O1.where-is-value

run_observer_plant r31-how-infinite src/eigenscript.c \
    '    if (isinf(raw)) return 0.0;' \
    '    /* PLANT: apply the relative-step formula even for an infinite step. */' \
    O4.how-infinite-step

# R31-9: ten independently named clause/order/index plants. The first two
# retain their original witnesses. Finite constant alternation isolates the
# oscillation arm; infinite alternation witnesses non-finite priority, and
# period-three and period-eleven NaN cycles isolate the retained-input window.
# A finite contracting alternation protects against counting overflowed steps.
run_stall_plant() {
    local id="$1" case_name="$2" old="$3" new="$4" mode dir log build rc verdict="" pattern
    stall_available=$((stall_available + 1))
    only "$id" || return 0
    stall_plants=$((stall_plants + 1))
    if [ "$ANCHORS" -eq 1 ]; then
        ANCHOR_ID="$id" replace "$ROOT/src/vm.c" "$old" "$new"
        return 0
    fi
    for mode in green plant; do
        if [ "$mode" = green ]; then dir="$PRISTINE"; else dir="$WORK/$id-plant"; fi
        if [ "$dir" = "$PRISTINE" ]; then pristine_tree || { verdict=BROKEN; echo "  $id: no pristine tree"; break; }
        elif [ ! -d "$dir" ] && ! seed_tree "$dir"; then verdict=BROKEN; echo "  $id: no plant tree"; break; fi
        if [ "$mode" = plant ] && ! replace "$dir/src/vm.c" "$old" "$new"; then verdict=BROKEN; break; fi
        build="$WORK/$id-$mode-build.log"
        (cd "$dir" && $TMO make) > "$build" 2>&1
        rc=$?
        if [ "$rc" -ne 0 ] || grep -q 'warning:' "$build"; then
            verdict=BROKEN; echo "  $id: build did not finish warning-free (rc=$rc):"
            tail -20 "$build" | sed 's/^/    | /'; break
        fi
        log="$WORK/$id-$mode.log"
        (cd "$dir" && $TMO python3 -W error tests/phase2/stall_contract.py src/eigenscript --case "$case_name") > "$log" 2> "$log.err"
        rc=$?
        if [ -s "$log.err" ]; then
            verdict=BROKEN; sed 's/^/    check stderr: /' "$log.err"; break
        fi
        pattern="^stall-contract: FAIL $case_name tier="
        if [ "$mode" = green ]; then
            if [ "$rc" -ne 0 ] || ! grep -qxF 'stall-contract: measured=4 failures=0' "$log"; then
                verdict=BROKEN; echo "  $id: unplanted named check failed (rc=$rc):"
                tail -20 "$log" | sed 's/^/    | /'; break
            fi
            stall_green=$((stall_green + 1))
            tail -1 "$log" | sed "s/^/    unplanted $id: /"
        elif [ "$rc" -eq 1 ] && [ "$(grep -Ec "$pattern" "$log")" -eq 4 ] &&
             grep -qxF 'stall-contract: measured=4 failures=4' "$log"; then
            verdict=KILLED
            grep -E "$pattern" "$log" | sed 's/^/    red: /'
        else
            verdict=SURVIVED; echo "  $id: four own-message failures absent (rc=$rc):"
            tail -20 "$log" | sed 's/^/    | /'
        fi
    done
    case "$verdict" in
        KILLED) stall_killed=$((stall_killed + 1)) ;;
        SURVIVED) stall_survived=$((stall_survived + 1)) ;;
        *) stall_broken=$((stall_broken + 1)); verdict=BROKEN ;;
    esac
    echo "stall plant $id: $verdict"
}

run_stall_plant r312-stall-nonfinite nan \
    '    if (obs_stall_window_nonfinite(s)) return 1;' \
    '    if (0 && obs_stall_window_nonfinite(s)) return 1; /* PLANT: no nonfinite arm */'
run_stall_plant r312-stall-diverging doubling \
    '    if (observer_slot_diverging(s)) return 1;' \
    '    if (0 && observer_slot_diverging(s)) return 1; /* PLANT: no diverging arm */'
run_stall_plant r314-stall-oscillating alternating \
    '    if (observer_slot_oscillating(s))' \
    '    if (0 && observer_slot_oscillating(s)) /* PLANT: no oscillating arm */'
run_stall_plant r314-stall-nonfinite-order infinite-alternating \
    '    if (obs_stall_window_nonfinite(s)) return 1;
    if (observer_slot_quiet(s)) return 1;
    if (observer_slot_diverging(s)) return 1;
    if (observer_slot_oscillating(s))
        return obs_stall_amplitude_noncontracting(s);' \
    '    if (observer_slot_oscillating(s))
        return obs_stall_amplitude_noncontracting(s); /* PLANT: finite-only veto before nonfinite */
    if (obs_stall_window_nonfinite(s)) return 1;
    if (observer_slot_quiet(s)) return 1;
    if (observer_slot_diverging(s)) return 1;'

run_stall_plant r317-stall-window-current nan-period3 \
    '    if (obs_stall_window_nonfinite(s)) return 1;' \
    '    if (!isfinite(s->last_value) || (0 && obs_stall_window_nonfinite(s))) return 1; /* PLANT: current value only */'
run_stall_plant r317-stall-window-extent nan-window-edge \
    'static int obs_stall_window_nonfinite(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s) + 1;' \
    'static int obs_stall_window_nonfinite(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s); /* PLANT: omit oldest retained input */'
run_stall_plant r317-stall-step-overflow overflow-contracting \
    '    if (obs_stall_window_nonfinite(s)) return 1;' \
    '    if (obs_stall_window_nonfinite(s) ||
        (s->v_window_count && s->v_rel &&
         !isfinite(s->v_rel[s->v_window_head ? s->v_window_head - 1 : s->v_cap - 1]))) return 1; /* PLANT: count overflowed finite-input step */'

run_stall_plant r312-stall-quiet quiet-jitter \
    '    if (observer_slot_quiet(s)) return 1;' \
    '    if (0 && observer_slot_quiet(s)) return 1; /* PLANT: no quiet arm */'

run_stall_plant r318-stall-window-index nan-prefix-jitter \
    'static int obs_stall_window_nonfinite(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s) + 1;
    if (n > full) n = full;
    if (!s->v_values) return 0;
    for (size_t i = 0; i < n; i++) {
        int idx = (int)s->values_head - 1 - (int)i;' \
    'static int obs_stall_window_nonfinite(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s) + 1;
    if (n > full) n = full;
    if (!s->v_values) return 0;
    for (size_t i = 0; i < n; i++) {
        int idx = (int)s->values_head - (int)i;'

run_stall_plant r319-stall-window-newest nan-newest-jitter \
    'static int obs_stall_window_nonfinite(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s) + 1;
    if (n > full) n = full;
    if (!s->v_values) return 0;
    for (size_t i = 0; i < n; i++) {
        int idx = (int)s->values_head - 1 - (int)i;' \
    'static int obs_stall_window_nonfinite(const ObserverSlot *s) {
    size_t n = s->values_count;
    size_t full = (size_t)observer_slot_window(s) + 1;
    if (n > full) n = full;
    if (!s->v_values) return 0;
    for (size_t i = 0; i < n; i++) {
        int idx = (int)s->values_head - 2 - (int)i;'

# O3: count both sides of four, decimal window syntax and each installed
# field, using the same exact MAP transcript. R32-1 deliberately permits a
# planted reader crash: the row captures it as a named case mismatch.
# The legacy plant consumes the third token as h_low before window/scale,
# just as the old reader did; the removed per-state h_low has no new home.
mutate_ocfg() {
    local id="$1" file="$2/src/tape_read.c" entropy="$2/src/eigenscript.c"
    case "$id" in
        r32-cfg-legacy-five)
            replace "$file" '                    if (fields != 4) {' \
                '                    if (fields != 4 && fields != 5) {' || return 1
            replace "$file" \
                '                    q0 = q; long window = strtol(q, &q, 10);' \
                '                    if (fields == 5) {
                        q0 = q; double legacy_h_low = strtod(q, &q);
                        ok &= (q != q0 && legacy_h_low > 0.0);
                    }
                    q0 = q; long window = strtol(q, &q, 10);' || return 1 ;;
        r32-cfg-at-least-four)
            replace "$file" '                    if (fields != 4) {' \
                '                    if (fields < 4) {' || return 1 ;;
        r32-cfg-at-most-four)
            replace "$file" '                    if (fields != 4) {' \
                '                    if (fields > 4) {' || return 1 ;;
        r32-cfg-binding)
            replace "$file" '                    o.binding = 0;' \
                '                    o.binding = 1;' || return 1 ;;
        r32-cfg-window-base)
            replace "$file" \
                '                    q0 = q; long window = strtol(q, &q, 10);' \
                '                    q0 = q; long window = strtol(q, &q, 0);' || return 1 ;;
        r32-cfg-drop-dh-zero)
            replace "$file" '    g_obs_dh_zero  = c->dh_zero;' '' || return 1 ;;
        r32-cfg-drop-dh-small)
            replace "$file" '    g_obs_dh_small = c->dh_small;' '' || return 1 ;;
        r32-cfg-drop-window)
            replace "$file" '    g_obs_window   = c->window;' '' || return 1 ;;
        r32-cfg-drop-scale)
            replace "$file" '    g_obs_scale    = c->scale;' '' || return 1 ;;
        r323-start-dh-zero)
            replace "$file" '    TapeObsCfg start = { OBSERVER_DH_ZERO_DEFAULT, OBSERVER_DH_SMALL_DEFAULT,' \
                '    TapeObsCfg start = { OBSERVER_DH_SMALL_DEFAULT, OBSERVER_DH_SMALL_DEFAULT,' || return 1 ;;
        r323-start-dh-small)
            replace "$file" '    TapeObsCfg start = { OBSERVER_DH_ZERO_DEFAULT, OBSERVER_DH_SMALL_DEFAULT,' \
                '    TapeObsCfg start = { OBSERVER_DH_ZERO_DEFAULT, OBSERVER_DH_ZERO_DEFAULT,' || return 1 ;;
        r323-start-scale)
            replace "$file" '    TapeObsCfg start = { OBSERVER_DH_ZERO_DEFAULT, OBSERVER_DH_SMALL_DEFAULT,
                         OBSERVER_SCALE_DEFAULT,' \
                '    TapeObsCfg start = { OBSERVER_DH_ZERO_DEFAULT, OBSERVER_DH_SMALL_DEFAULT,
                         OBSERVER_DH_SMALL_DEFAULT,' || return 1 ;;
        r323-positive-dh-zero)
            replace "$file" '    if (!(o->dh_zero > 0.0) || !(o->dh_small > 0.0))' \
                '    if (!(o->dh_small > 0.0))' || return 1 ;;
        r323-window-max)
            replace "$file" '                                window <= OBSERVER_WINDOW_MAX) ? (int)window : 0;' \
                '                                window < OBSERVER_WINDOW_MAX) ? (int)window : 0;' || return 1 ;;
        r323-window-narrow)
            replace "$file" '                                window <= OBSERVER_WINDOW_MAX) ? (int)window : 0;' \
                '                                window <= OBSERVER_WINDOW_MAX) ? (int)window : (int)window;' || return 1 ;;
        r323-scale-token)
            replace "$file" '                    q0 = q; o.scale = strtod(q, &q);
                    ok &= (q != q0 && (*q == '"'"'\0'"'"' || isspace((unsigned char)*q)));' \
                '                    q0 = q; o.scale = strtod(q, &q);
                    ok &= (q != q0);' || return 1 ;;
        r323-entropy-converged-low)
            replace "$entropy" '    return (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' \
                '    return (s->ent_entropy < OBSERVER_DH_SMALL_DEFAULT) ? 1 : 0;' || return 1 ;;
        r323-entropy-converged-high)
            replace "$entropy" '    return (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' \
                '    return (s->ent_entropy < OBSERVER_WINDOW_N) ? 1 : 0;' || return 1 ;;
        r323-entropy-stable-low)
            replace "$entropy" '    if (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) return 0;' \
                '    if (s->ent_entropy < OBSERVER_DH_SMALL_DEFAULT) return 0;' || return 1 ;;
        r323-entropy-stable-high)
            replace "$entropy" '    if (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) return 0;' \
                '    if (s->ent_entropy < OBSERVER_WINDOW_N) return 0;' || return 1 ;;
        r324-guard-dh-zero)
            replace "$file" '                    q0 = q; o.dh_zero = strtod(q, &q);
                    ok &= (q != q0 && (*q == '"'"'\0'"'"' || isspace((unsigned char)*q)));' \
                '                    q0 = q; o.dh_zero = strtod(q, &q);
                    ok &= (q != q0 || (*q == '"'"'\0'"'"' || isspace((unsigned char)*q)));' || return 1 ;;
        r324-keyword-blank)
            replace "$file" '                    (body[3] == '"'"'\0'"'"' || isspace((unsigned char)body[3]))) {' \
                '                    (body[3] == '"'"'\0'"'"' || isblank((unsigned char)body[3]))) {' || return 1 ;;
        r324-count-blank)
            replace "$file" '                        while (*q && !isspace((unsigned char)*q)) q++;' \
                '                        while (*q && !isblank((unsigned char)*q)) q++;' || return 1 ;;
        r324-entropy-converged-tight)
            replace "$entropy" '    return (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' \
                '    return (s->ent_entropy < 0.101) ? 1 : 0;' || return 1 ;;
        r324-entropy-stable-tight)
            replace "$entropy" '    if (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) return 0;' \
                '    if (s->ent_entropy < 0.098) return 0;' || return 1 ;;
        r324-report-partial)
            replace "$entropy" '    if (fabs(s->ent_dH) < g_obs_dh_small && s->ent_entropy >= OBSERVER_H_LOW_DEFAULT) return "stable";' \
                '    if (fabs(s->ent_dH) < g_obs_dh_small && s->ent_entropy >= OBSERVER_H_LOW_DEFAULT) return "";' || return 1 ;;
        r325-entropy-converged-float)
            replace "$entropy" '    return (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' \
                '    return (s->ent_entropy < 0.1f) ? 1 : 0;' || return 1 ;;
        r325-entropy-stable-float)
            replace "$entropy" '    if (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) return 0;' \
                '    if (s->ent_entropy < 0.1f) return 0;' || return 1 ;;
        r326-entropy-converged-strict)
            replace "$entropy" '    return (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' \
                '    return (s->ent_entropy <= OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' || return 1 ;;
        r326-entropy-stable-strict)
            replace "$entropy" '    if (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) return 0;' \
                '    if (s->ent_entropy <= OBSERVER_H_LOW_DEFAULT) return 0;' || return 1 ;;
        r326-entropy-field)
            replace "$entropy" '    return (s->ent_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' \
                '    return (s->ent_last_entropy < OBSERVER_H_LOW_DEFAULT) ? 1 : 0;' || return 1 ;;
        r326-record-position)
            replace "$file" '                    o.binding = 0;
                    q0 = q; o.dh_zero = strtod(q, &q);' \
                '                    o.rec = 0;
                    q0 = q; o.dh_zero = strtod(q, &q);' || return 1 ;;
        r327-refuse-count-table)
            replace "$file" '"fields, expected 4: %s\n", fields, p);
                        free(streams);' \
                '"fields, expected 4: %s\n", fields, p);
                        free(ps);' || return 1 ;;
        r327-refuse-parse-table)
            replace "$file" \
                'if (!ok) { free(streams); return obs_cfg_refuse("truncated record", p); }' \
                'if (!ok) { free(ps); return obs_cfg_refuse("truncated record", p); }' || return 1 ;;
        r327-refuse-range-table)
            replace "$file" 'return obs_cfg_refuse("truncated record", p); }
                    if (!obs_cfg_rec_ok(&o, p)) { free(streams); return 0; }' \
                'return obs_cfg_refuse("truncated record", p); }
                    if (!obs_cfg_rec_ok(&o, p)) { free(ps); return 0; }' || return 1 ;;
        r327-record-next)
            replace "$file" '                o.rec = t->nrecs;
                o.scope = ps->scope;' \
                '                o.rec = t->nrecs + 1;
                o.scope = ps->scope;' || return 1 ;;
        r326-record-stream)
            replace "$file" '                    o.binding = 0;
                    q0 = q; o.dh_zero = strtod(q, &q);' \
                '                    o.stream = 0;
                    q0 = q; o.dh_zero = strtod(q, &q);' || return 1 ;;
        *) echo "unknown ocfg mutation: $id"; return 1 ;;
    esac
}
# One tree serves every O-configuration plant: it is seeded once from the built
# pristine tree, so no ocfg plant pays for a full build (33 full builds, one per
# plant, once took the hosted self-test job to its time limit). Each plant first
# restores the files a plant may edit from the pristine tree: a fresh copy, so
# make sees it as newer than its object.
OCFG_TREE="$WORK/ocfg-plant"
OCFG_SEEN=""; OCFG_GREEN_SUM=""
ocfg_restore() {
    local f
    for f in src/tape_read.c src/eigenscript.c tests/phase2/ocfg_map_check.py; do
        cmp -s "$PRISTINE/$f" "$OCFG_TREE/$f" || cp "$PRISTINE/$f" "$OCFG_TREE/$f" || return 1
    done
}
run_ocfg_plant() {
    local id="$1" case_name="$2" mode dir log build rc verdict="" trans="" pattern sum
    ocfg_available=$((ocfg_available + 1))
    only "$id" || return 0
    ocfg_plants=$((ocfg_plants + 1))
    if [ "$ANCHORS" -eq 1 ]; then
        ANCHOR_ID="$id" mutate_ocfg "$id" "$ROOT"
        return 0
    fi
    for mode in green plant transverse; do
        if [ "$mode" = green ]; then dir="$PRISTINE"; else dir="$OCFG_TREE"; fi
        if [ "$dir" = "$PRISTINE" ]; then pristine_tree || { verdict=BROKEN; echo "  $id: no pristine tree"; break; }
        elif [ ! -d "$dir" ] && ! seed_tree "$dir"; then verdict=BROKEN; echo "  $id: no plant tree"; break; fi
        if [ "$mode" = plant ]; then
            if ! ocfg_restore; then verdict=BROKEN; echo "  $id: restore of the shared tree failed"; break; fi
            if ! mutate_ocfg "$id" "$dir"; then verdict=BROKEN; break; fi
        elif [ "$mode" = transverse ]; then
            if ! replace "$dir/tests/phase2/ocfg_map_check.py" \
                '                if not matched:' \
                '                if False and not matched:'; then trans=BROKEN; break; fi
        fi
        # Transverse reuses the already measured product; only the assertion
        # has changed, and its mismatch must remain visible in the summary.
        if [ "$mode" != transverse ]; then
            build="$WORK/$id-$mode-build.log"
            (cd "$dir" && $TMO make) > "$build" 2>&1
            rc=$?
            if [ "$rc" -ne 0 ] || grep -q 'warning:' "$build"; then
                verdict=BROKEN; echo "  $id: build did not finish warning-free (rc=$rc):"
                tail -20 "$build" | sed 's/^/    | /'; break
            fi
            # The shared tree must not serve a stale product: this binary has
            # to differ from the unplanted one and from every earlier plant's.
            sum=$(cksum < "$dir/src/eigenscript" | tr ' ' ':') || { verdict=BROKEN; break; }
            if [ "$mode" = green ]; then
                OCFG_GREEN_SUM="$sum"
            else
                case " $OCFG_GREEN_SUM$OCFG_SEEN " in
                    *" $sum "*) verdict=BROKEN
                        echo "  $id: the plant build repeats an earlier binary ($sum)"; break ;;
                esac
                OCFG_SEEN="$OCFG_SEEN $sum"
            fi
        fi
        log="$WORK/$id-$mode.log"
        (cd "$dir" && $TMO python3 -W error tests/phase2/ocfg_map_check.py src/eigenscript --case "$case_name") > "$log" 2> "$log.err"
        rc=$?
        if [ -s "$log.err" ] || grep -q '^ocfg-map: BROKEN' "$log" || [ "$rc" -gt 1 ]; then
            verdict=BROKEN; echo "  $id: check did not complete (rc=$rc)"
            cat "$log" "$log.err"; break
        fi
        pattern="^ocfg-map: FAIL O3.ocfg-no-hlow case=$case_name tier="
        if [ "$mode" = green ]; then
            if [ "$rc" -ne 0 ] || ! grep -qxF 'ocfg-map: examined=4 mismatches=0 failures=0 controls=4 control_failures=0' "$log"; then
                verdict=BROKEN; echo "  $id: unplanted named check failed (rc=$rc)"; cat "$log"; break
            fi
            ocfg_green=$((ocfg_green + 1))
            tail -1 "$log" | sed "s/^/    unplanted $id: /"
        elif [ "$mode" = plant ]; then
            if [ "$rc" -eq 1 ] && [ "$(grep -Ec "$pattern" "$log")" -eq 4 ] &&
               grep -qxF 'ocfg-map: examined=4 mismatches=4 failures=4 controls=4 control_failures=0' "$log"; then
                verdict=KILLED; cat "$log" | sed 's/^/    red: /'
            else
                verdict=SURVIVED; echo "  $id: four own-message failures absent (rc=$rc)"; cat "$log"; break
            fi
        elif [ "$rc" -eq 0 ] && ! grep -Eq "$pattern" "$log" &&
             grep -qxF 'ocfg-map: examined=4 mismatches=4 failures=0 controls=4 control_failures=0' "$log"; then
            trans=TRANSVERSE; tail -1 "$log" | sed 's/^/    assertion deleted: /'
        else
            trans=BROKEN; echo "  $id: assertion-deleted check lost the live mismatch"; cat "$log"
        fi
    done
    case "$verdict" in
        KILLED) ocfg_killed=$((ocfg_killed + 1)) ;;
        SURVIVED) ocfg_survived=$((ocfg_survived + 1)) ;;
        *) ocfg_broken=$((ocfg_broken + 1)); verdict=BROKEN ;;
    esac
    [ "$trans" != TRANSVERSE ] || ocfg_transverse=$((ocfg_transverse + 1))
    echo "ocfg plant $id: $verdict transverse=${trans:-not-run}"
}
run_ocfg_plant r32-cfg-legacy-five cfg-5-fields
run_ocfg_plant r32-cfg-at-least-four cfg-6-fields
run_ocfg_plant r32-cfg-at-most-four cfg-3-fields
run_ocfg_plant r32-cfg-binding cfg-install-window
run_ocfg_plant r32-cfg-window-base cfg-4-window-hex
run_ocfg_plant r32-cfg-drop-dh-zero cfg-install-dh-zero
run_ocfg_plant r32-cfg-drop-dh-small cfg-install-dh-small
run_ocfg_plant r32-cfg-drop-window cfg-install-window
run_ocfg_plant r32-cfg-drop-scale cfg-install-scale

# R32-2: start defaults, retained guards, window bounds and live entropy.
run_ocfg_plant r323-start-dh-zero cfg-start-tiny
run_ocfg_plant r323-start-dh-small cfg-start-p1
run_ocfg_plant r323-start-scale cfg-start-p2
run_ocfg_plant r323-positive-dh-zero cfg-dh-zero-0
run_ocfg_plant r323-window-max cfg-window-64
run_ocfg_plant r323-window-narrow cfg-window-wide
run_ocfg_plant r323-scale-token cfg-scale-junk
run_ocfg_plant r323-entropy-converged-low cfg-entropy-ec-low
run_ocfg_plant r323-entropy-converged-high cfg-entropy-ec-high
run_ocfg_plant r323-entropy-stable-low cfg-entropy-es-low
run_ocfg_plant r323-entropy-stable-high cfg-entropy-es-high

# R32-3: the third critic's survivors (a field guard, the two whitespace
# classes), the constant bracketed within 0.002, and the third reader's tail.
run_ocfg_plant r324-guard-dh-zero cfg-dh-zero-junk
run_ocfg_plant r324-keyword-blank cfg-sep-vtab-keyword
run_ocfg_plant r324-count-blank cfg-sep-vtab-field
run_ocfg_plant r324-entropy-converged-tight cfg-entropy-ec-above
run_ocfg_plant r324-entropy-stable-tight cfg-entropy-es-below
run_ocfg_plant r324-report-partial cfg-entropy-report-partial

# R32-4: the fourth critic's float literal (0.1f is 0.1 + 1.49e-9).
run_ocfg_plant r325-entropy-converged-float cfg-entropy-ec-near-above
run_ocfg_plant r325-entropy-stable-float cfg-entropy-es-near-above

# R32-5: strictness at exactly 0.1, the wrong slot field, and a record's
# position and stream (the fifth critic's survivors and the identifier sweep).
run_ocfg_plant r326-entropy-converged-strict cfg-entropy-dict-ec-equal
run_ocfg_plant r326-entropy-stable-strict cfg-entropy-dict-es-equal
run_ocfg_plant r326-entropy-field cfg-entropy-dict-ec-equal
run_ocfg_plant r326-record-position cfg-install-mid-before
run_ocfg_plant r326-record-stream cfg-install-other-stream

# R32-6: the three refusals release the stream table (a second declared
# stream tells it from the current stream's entry), and a record does not
# reach one record later than its own position.
run_ocfg_plant r327-refuse-count-table cfg-stream1-5-fields
run_ocfg_plant r327-refuse-parse-table cfg-stream1-window-text
run_ocfg_plant r327-refuse-range-table cfg-stream1-window-3
run_ocfg_plant r327-record-next cfg-install-inner-next

if [ "$ANCHORS" -eq 1 ]; then
    python3 -W error - "$ANCHOR_MANIFEST" \
        "$plants" "$stall_plants" "$ocfg_plants" \
        "$EXPECTED_PLANTS" "$EXPECTED_STALL" "$EXPECTED_OCFG" <<'PY'
import pathlib
import sys

manifest = pathlib.Path(sys.argv[1])
groups = [int(value) for value in sys.argv[2:5]]
expected_groups = [int(value) for value in sys.argv[5:8]]
examined = sum(groups)
expected = sum(expected_groups)
missing = ambiguous = 0
for meta in sorted(manifest.glob('*.meta'), key=lambda p: int(p.stem)):
    plant, path = meta.read_text(encoding='utf-8').splitlines()
    old = meta.with_suffix('.old').read_text(encoding='utf-8')
    count = pathlib.Path(path).read_text(encoding='utf-8').count(old)
    if count == 0:
        missing += 1
        print(f'plant-anchors: FAIL: {plant}: {path} anchor is missing')
    elif count != 1:
        ambiguous += 1
        print(f'plant-anchors: FAIL: {plant}: {path} anchor is ambiguous ({count} occurrences)')
if examined != expected:
    print(f'plant-anchors: FAIL: population examined={examined} expected={expected}')
print(f'plant-anchors: examined={examined} missing={missing} ambiguous={ambiguous}')
sys.exit(0 if examined == expected and missing == 0 and ambiguous == 0 else 1)
PY
    rc=$?
    VERDICT_DONE=1
    exit "$rc"
fi

echo "plants=$plants killed=$killed survived=$survived broken=$broken transverse=$transverse"
echo "observer-unplanted=$observer_green expected=$EXPECTED_OBSERVER"
echo "observer-oracle=$oracle_red expected=$EXPECTED_ORACLE oracle-unplanted=$oracle_green"
echo "stall-plants=$stall_plants killed=$stall_killed survived=$stall_survived broken=$stall_broken"
echo "stall-unplanted=$stall_green expected=$EXPECTED_STALL"
echo "ocfg-plants=$ocfg_plants killed=$ocfg_killed survived=$ocfg_survived broken=$ocfg_broken transverse=$ocfg_transverse"
echo "ocfg-unplanted=$ocfg_green expected=$EXPECTED_OCFG"
VERDICT_DONE=1
if [ -n "$ONLY" ]; then
    if [ $((plants + stall_plants + ocfg_plants)) -eq "$ONLY_N" ] &&
       [ "$killed" -eq "$plants" ] && [ "$transverse" -eq "$plants" ] &&
       [ "$stall_killed" -eq "$stall_plants" ] && [ "$stall_green" -eq "$stall_plants" ] &&
       [ "$ocfg_killed" -eq "$ocfg_plants" ] && [ "$ocfg_green" -eq "$ocfg_plants" ] && [ "$ocfg_transverse" -eq "$ocfg_plants" ]; then
        echo "phase2-plants: RESTRICTED selected=$ONLY examined=$plants stall-examined=$stall_plants ocfg-examined=$ocfg_plants available=$available stall-available=$stall_available ocfg-available=$ocfg_available; full population not checked"
        exit 3
    fi
    echo "phase2-plants: FAIL: restricted plants $ONLY did not all complete their named checks and transverse controls"
    exit 1
fi
if [ "$available" -eq "$EXPECTED_PLANTS" ] && [ "$plants" -eq "$EXPECTED_PLANTS" ] && \
   [ "$killed" -eq "$plants" ] && [ "$transverse" -eq "$plants" ] && \
   [ "$observer_green" -eq "$EXPECTED_OBSERVER" ] &&
   [ "$oracle_red" -eq "$EXPECTED_ORACLE" ] && [ "$oracle_green" -eq 1 ] &&
   [ "$stall_available" -eq "$EXPECTED_STALL" ] && [ "$stall_plants" -eq "$EXPECTED_STALL" ] &&
   [ "$stall_killed" -eq "$EXPECTED_STALL" ] && [ "$stall_green" -eq "$EXPECTED_STALL" ] &&
   [ "$ocfg_available" -eq "$EXPECTED_OCFG" ] && [ "$ocfg_plants" -eq "$EXPECTED_OCFG" ] &&
   [ "$ocfg_killed" -eq "$EXPECTED_OCFG" ] && [ "$ocfg_green" -eq "$EXPECTED_OCFG" ] &&
   [ "$ocfg_transverse" -eq "$EXPECTED_OCFG" ]; then
    echo "phase2-plants: PASS"; exit 0
fi
echo "phase2-plants: FAIL"; exit 1
