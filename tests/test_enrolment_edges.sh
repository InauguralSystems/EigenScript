#!/usr/bin/env bash
# Load-bearing edge fixtures for the executable-enrolment graph (#1880).
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d "${TMPDIR:-/tmp}/eigs-enrol-edges.XXXXXX") || exit 1
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/.github/workflows" "$WORK/tests/sections" "$WORK/tests/phase2" "$WORK/tools" "$WORK/bench" "$WORK/src"

cat >"$WORK/tests/run_all_tests.sh" <<'EOF'
: <<'EXAMPLE'
bash tools/argument_only.sh
EXAMPLE
bash tools/phase2_cost.sh
EOF
cat >"$WORK/.github/workflows/ci.yml" <<'EOF'
jobs:
  gate:
    env:
      NOTE: |
        gfx_headless_run() { shift; "$@"; }
    steps:
      - run: make freestanding-check
      - run: make lsp
      - run: bash bench/check_regression.sh
      - run: |
          make indented-check
      - run: |
          run_bounded() { shift; "$@"; }
          run_bounded 30 $EIGS tests/does_run.eigs
      - run: |
          run_bounded 30 $EIGS tests/never_run.eigs
          gfx_headless_run 30 $EIGS tests/never_run.eigs
EOF
cat >"$WORK/Makefile" <<'EOF'
LSP := src/eigenlsp
freestanding-check:
	bash tools/freestanding_check.sh
lsp: $(LSP)
$(LSP): src/stdlib.h src/builtin.h
src/stdlib.h: tools/gen_lsp_stdlib_index.sh
	bash tools/gen_lsp_stdlib_index.sh
src/builtin.h: tools/gen_lsp_builtin_index.sh
	bash tools/gen_lsp_builtin_index.sh
indented-check:
	bash tools/indented_check.sh
EOF
cat >"$WORK/tests/sections/fixture.sh" <<'EOF'
python3 tests/test_importer.py
bash tests/phase2/slot_layer.sh
variant=$("$TESTS_DIR/../tools/subst_tool.sh" "$TESTS_DIR/..")
inline=$(tools/bare_subst.sh)
echo "$(tools/quoted_subst.sh)"
$TMO python3 tools/after_expansion.py
"$BASH" "$TESTS_DIR/../tools/after_quoted_expansion.sh"
${TMO:+$TMO }bash tools/glued_expansion.sh
env A=1 sudo bash tools/wrapper_chain.sh
nice -n 5 bash tools/nice.sh
timeout -s KILL 30 bash tools/timeout.sh
env -u V bash tools/env.sh
stdbuf -o L bash tools/stdbuf.sh
ionice -c 3 bash tools/ionice.sh
timeout "$@" 5 bash tools/variable_prefix.sh
env -S 'X=x' bash tools/split_prefix.sh
sudo -u nobody bash tools/sudo.sh
exec -a alias bash tools/exec.sh
/usr/bin/sudo --help bash tools/argument_only.sh
timeout --help bash tools/argument_only.sh
bash -c 'exec -a name bash tools/argument_only.sh'
echo "$BASH" tools/argument_only.sh
EOF
cat >"$WORK/tests/test_importer.py" <<'EOF'
import tools.ai_benchmark
import subprocess
subprocess.run(["python3", "tools/phase2_inventory.py"])
print("tools/orphan.py")
EOF
cat >"$WORK/tests/test_helper_name.py" <<'EOF'
import subprocess
from helpers import run_bounded
run_bounded()
subprocess.run("run_bounded 30 $EIGS tests/never_run.eigs", shell=True)
subprocess.run("$EIGS tests/does_run.eigs", shell=True)
EOF
cat >"$WORK/tests/test_strings.py" <<'EOF'
import os
import subprocess
subprocess.run('run_bounded() { shift; "$@"; }; run_bounded 30 $EIGS tests/t.eigs', shell=True)
subprocess.run(". tests/helpers.sh; run_bounded 30 $EIGS tests/u.eigs", shell=True)
subprocess.run("run_bounded 30 $EIGS tests/never_run.eigs", shell=True)
subprocess.run(". tests/helpers.sh; gfx_headless_run 30 $EIGS tests/never_run.eigs", shell=True)
subprocess.run(". tests/helpers.sh; run_bounded 30 $EIGS tests/never_run.eigs")
subprocess.run(': "$(. tests/helpers.sh; run_bounded 30 $EIGS tests/subst.eigs)"; run_bounded 30 $EIGS tests/never_run.eigs', shell=True)
os.system(". tests/helpers.sh; run_bounded 30 $EIGS tests/system.eigs")
EOF
# The embedded shell sources helpers.sh and its library. A different caller
# of that same library keeps its own launcher private.
printf '. tests/library.sh\n' >"$WORK/tests/helpers.sh"
printf 'run_bounded() { shift; "$@"; }\n' >"$WORK/tests/library.sh"
printf '. tests/library.sh\ngfx_headless_run() { shift; "$@"; }\n' >"$WORK/tests/other.sh"
: >"$WORK/tests/t.eigs"
: >"$WORK/tests/u.eigs"
: >"$WORK/tests/system.eigs"
: >"$WORK/tests/subst.eigs"
printf 'print of 1\n' >"$WORK/tests/never_run.eigs"
printf 'print of 1\n' >"$WORK/tests/does_run.eigs"
cat >"$WORK/tests/phase2/slot_layer.sh" <<'EOF'
python3 tools/phase2_inventory.py
EOF
cat >"$WORK/bench/check_regression.sh" <<'EOF'
bash tools/phase2_cost.sh
EOF
for f in freestanding_check.sh gen_lsp_stdlib_index.sh gen_lsp_builtin_index.sh phase2_cost.sh indented_check.sh subst_tool.sh bare_subst.sh quoted_subst.sh \
         after_quoted_expansion.sh glued_expansion.sh wrapper_chain.sh nice.sh timeout.sh env.sh stdbuf.sh ionice.sh sudo.sh exec.sh variable_prefix.sh split_prefix.sh argument_only.sh; do
    printf '#!/bin/sh\n' >"$WORK/tools/$f"
done
for f in ai_benchmark.py phase2_inventory.py orphan.py after_expansion.py; do printf '# fixture\n' >"$WORK/tools/$f"; done

python3 "$ROOT/tools/enrolment_edges.py" "$WORK" >"$WORK/edges"
bad=0
row() {
    if grep -Fxq "$2" "$WORK/edges"; then echo "  PASS: $1"
    else echo "  FAIL: $1 (missing edge: $2)"; bad=1; fi
}
row "make recipe" $'@make:freestanding-check\ttools/freestanding_check.sh'
row "make prerequisite: stdlib generator" $'@make:src/stdlib.h\ttools/gen_lsp_stdlib_index.sh'
row "make prerequisite: builtin generator" $'@make:src/builtin.h\ttools/gen_lsp_builtin_index.sh'
row "Python import" $'tests/test_importer.py\ttools/ai_benchmark.py'
row "Python argv literal from nested tests" $'tests/test_importer.py\ttools/phase2_inventory.py'
row "bench script" $'bench/check_regression.sh\ttools/phase2_cost.sh'
row "suite command after a here-document" $'tests/run_all_tests.sh\ttools/phase2_cost.sh'
if grep -Fxq $'tests/run_all_tests.sh\ttools/argument_only.sh' "$WORK/edges"; then
    echo "  FAIL: suite here-document text enrolled tools/argument_only.sh"; bad=1
else
    echo "  PASS: suite here-document text creates no execution edge"
fi
row "indented workflow make" $'.github/workflows/ci.yml\t@make:indented-check'
row "indented make recipe reaches tool" $'@make:indented-check\ttools/indented_check.sh'
row "command substitution in an assignment" $'tests/sections/fixture.sh\ttools/subst_tool.sh'
row "bare command substitution" $'tests/sections/fixture.sh\ttools/bare_subst.sh'
row "quoted command substitution" $'tests/sections/fixture.sh\ttools/quoted_subst.sh'
# #2559: bash runs the word after one that is nothing but an expansion when
# the expansion is empty (`$TMO python3 x.py`, as tools/phase2_plants.sh has
# it), and an interpreter may be held in a variable (`"$BASH" x.sh`, as
# tests/run_all_tests.sh has it).  A word after `echo` is an argument.
row "command after a word that is only an expansion" $'tests/sections/fixture.sh\ttools/after_expansion.py'
row "interpreter held in a quoted variable" $'tests/sections/fixture.sh\ttools/after_quoted_expansion.sh'
row "expansion written against the command word" $'tests/sections/fixture.sh\ttools/glued_expansion.sh'
row "wrappers in either order" $'tests/sections/fixture.sh\ttools/wrapper_chain.sh'
for wrapper in nice timeout env stdbuf ionice sudo exec variable_prefix split_prefix; do
    row "$wrapper options preserve the invoked script" "tests/sections/fixture.sh"$'\t'"tools/$wrapper.sh"
done
if grep -Fq $'tests/sections/fixture.sh\ttools/argument_only.sh' "$WORK/edges"; then
    echo "  FAIL: an argument after an expansion falsely enrolled tools/argument_only.sh"; bad=1
else
    echo "  PASS: an argument after an expansion is not an execution edge"
fi
if grep -Fq $'tests/test_importer.py\ttools/orphan.py' "$WORK/edges"; then
    echo "  FAIL: print string falsely enrolled tools/orphan.py"; bad=1
else
    echo "  PASS: print string is not an execution edge"
fi
# #2559: a Python file defines no shell function.  Read as shell, the call
# statement `run_bounded()` was a definition of that launcher, so the string
# the file hands to sh read as a launch of the program after it -- where sh
# answers "run_bounded: not found" (127) and the program never runs.  The row
# before it shows the file's shell strings are read at all.
row "program run from a Python shell string" $'tests/test_helper_name.py\ttests/does_run.eigs'
if grep -Fq $'tests/test_helper_name.py\ttests/never_run.eigs' "$WORK/edges"; then
    echo "  FAIL: a Python call statement defined a shell launcher and falsely enrolled tests/never_run.eigs"; bad=1
else
    echo "  PASS: a Python call statement does not define a shell launcher"
fi
# #2579: each shell string and each workflow run block starts a fresh shell.
row "Python shell string uses its own launcher" $'tests/test_strings.py\ttests/t.eigs'
row "Python shell string uses a transitively sourced launcher" $'tests/test_strings.py\ttests/u.eigs'
row "a command substitution uses its own launcher" $'tests/test_strings.py\ttests/subst.eigs'
row "os.system uses the sourced launcher" $'tests/test_strings.py\ttests/system.eigs'
if grep -Fxq $'tests/test_strings.py\ttests/never_run.eigs' "$WORK/edges"; then
    echo "  FAIL: a launcher was read outside the shell string that defines or sources it"; bad=1
else
    echo "  PASS: only the string that runs a shell with the launcher can use it"
fi
row "workflow block uses its own launcher" $'.github/workflows/ci.yml\ttests/does_run.eigs'
if grep -Fxq $'.github/workflows/ci.yml\ttests/never_run.eigs' "$WORK/edges"; then
    echo "  FAIL: a workflow block inherited a launcher from another YAML value"; bad=1
else
    echo "  PASS: workflow blocks use only their own definitions and sources"
fi
# A whole shell file the tokenizer stops on while `bash -n` accepts it must
# fail the gate, naming file and line -- never pass on the prefix (#2559).
# SHELL_TOKENS_PLANT_GAP makes the tokenizer stop at the marker.
printf 'bash tools/phase2_cost.sh\n: PLANT_GAP_MARK\nbash tools/indented_check.sh\n' >"$WORK/tests/gap.sh"
gap_rc=0
SHELL_TOKENS_PLANT_GAP=PLANT_GAP_MARK python3 "$ROOT/tools/enrolment_edges.py" "$WORK" \
    >"$WORK/gap.out" 2>"$WORK/gap.err" || gap_rc=$?
if [ "$gap_rc" -eq 2 ] && grep -Fq 'INSTRUMENT ERROR: tests/gap.sh:2: ' "$WORK/gap.err"; then
    echo "  PASS: plant: enrolment edges refuse a file bash accepts but the tokenizer stops on"
else
    echo "  FAIL: plant: enrolment edges passed on a prefix (rc=$gap_rc)"; cat "$WORK/gap.err"; bad=1
fi
dv_rc=0
SHELL_TOKENS_PLANT_GAP=PLANT_GAP_MARK python3 "$ROOT/tools/_derive_variants.py" --shell "$WORK/tests/gap.sh" \
    >"$WORK/dv.out" 2>"$WORK/dv.err" || dv_rc=$?
if [ "$dv_rc" -eq 2 ] && grep -Fq 'INSTRUMENT ERROR: gap.sh:2: ' "$WORK/dv.err"; then
    echo "  PASS: plant: variant deriver refuses a file bash accepts but the tokenizer stops on"
else
    echo "  FAIL: plant: variant deriver derived from a prefix (rc=$dv_rc)"; cat "$WORK/dv.err"; bad=1
fi
pt_rc=0
PORTABILITY_BASH=/bin/bash PORTABILITY_MAX_MAJOR=99 PORTABILITY_FILES="$WORK/tests/gap.sh" \
    PORTABILITY_FILE_FLOOR=1 PORTABILITY_RUN_TARGETS= PORTABILITY_RUN_N=0 \
    SHELL_TOKENS_PLANT_GAP=PLANT_GAP_MARK bash "$ROOT/tools/portability_parse_check.sh" \
    >"$WORK/pt.out" 2>&1 || pt_rc=$?
if [ "$pt_rc" -ne 0 ] && grep -Fq "INSTRUMENT ERROR: $WORK/tests/gap.sh:2: " "$WORK/pt.out"; then
    echo "  PASS: plant: portability check refuses a file bash accepts but the tokenizer stops on"
else
    echo "  FAIL: plant: portability check read a prefix (rc=$pt_rc)"; cat "$WORK/pt.out"; bad=1
fi
# Control: a file bash rejects too is read up to the line where it stops.
printf 'bash tools/phase2_cost.sh\n: PLANT_GAP_MARK "unclosed\n' >"$WORK/tests/gap.sh"
ctl_rc=0
SHELL_TOKENS_PLANT_GAP=PLANT_GAP_MARK python3 "$ROOT/tools/enrolment_edges.py" "$WORK" \
    >"$WORK/gap.out" 2>"$WORK/gap.err" || ctl_rc=$?
if [ "$ctl_rc" -eq 0 ] && grep -Fxq $'tests/gap.sh\ttools/phase2_cost.sh' "$WORK/gap.out"; then
    echo "  PASS: control: a file bash rejects is read up to where it stops"
else
    echo "  FAIL: control: rc=$ctl_rc for a file bash rejects"; cat "$WORK/gap.err"; bad=1
fi
exit "$bad"
