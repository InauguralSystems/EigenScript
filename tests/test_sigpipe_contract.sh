#!/usr/bin/env bash
set -u
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
source "$ROOT/tests/lsan_classify.sh"
unset EIGS_TRACE EIGS_REPLAY EIGS_OBS_FORCE PORT
EIGS=${EIGENSCRIPT:-$ROOT/src/eigenscript}
variant=
for candidate in "$ROOT"/build/*/eigenscript; do
    if [ "$EIGS" -ef "$candidate" ]; then
        variant=$(basename "$(dirname "$candidate")")
        break
    fi
done
if [ -n "${SIGPIPE_VARIANT:-}" ] && [ "$SIGPIPE_VARIANT" != "$variant" ]; then
    echo "FAIL: SIGPIPE_VARIANT=$SIGPIPE_VARIANT does not own the selected CLI $EIGS" >&2
    exit 1
fi
if [ -z "$variant" ]; then
    variant=release
    echo "SIGPIPE contract: no matching CLI variant (build.sh layout); using release"
fi
case "$variant" in
    asan*) http_variant=asan-server ;;
    tsan*) http_variant=tsan-server ;;
    server|server-db) http_variant=$variant ;;
    *) http_variant=server ;;
esac
echo "SIGPIPE contract: runtime=$variant HTTP=$http_variant"
# File/auxiliary targets never repoint src/eigenscript or auxiliary aliases.
make --no-print-directory -C "$ROOT" "build/$variant/eigenscript" \
    "SIGPIPE_VARIANT=$variant" sigpipe-contract-test || exit 1
make --no-print-directory -C "$ROOT" "SIGPIPE_VARIANT=$http_variant" \
    sigpipe-contract-test || exit 1

pass=0; fail=0
row() {
    local name=$1 output rc classification
    shift
    output=$("$@" 2>&1); rc=$?
    classification=0
    lsan_classify "$output" || classification=$?
    if [ "$rc" -eq 0 ] && [ "$classification" -eq 2 ]; then
        pass=$((pass + 1)); echo "PASS: $name"
    elif [ "$rc" -ne 0 ] && grep -q '^setup could not bind' <<< "$output"; then
        # A port the test could not get is an environment fault, not a SIGPIPE
        # result (#2099): still a failure, but labelled so it never reads as one.
        fail=$((fail + 1)); echo "FAIL: $name: SETUP could not bind, not a SIGPIPE contract result (rc=$rc)"
    else
        fail=$((fail + 1)); echo "FAIL: $name (rc=$rc sanitizer=$classification)"
    fi
    if [ -n "$output" ]; then printf '%s\n' "$output" | sed 's/^/    /'; fi
}
# Extract every match of the ERE in $PAT from stdin, one per line. grep -o is
# not POSIX (GNU and BSD differ), so awk match() extracts; the pattern comes
# through the environment, never awk -v, and carries no backslash.
extract_matches() {
    PAT="$1" awk 'BEGIN { p = ENVIRON["PAT"] }
        { line = $0
          while (match(line, p)) {
              print substr(line, RSTART, RLENGTH)
              line = substr(line, RSTART + RLENGTH)
          } }'
}
# Check the source tree across build profiles. Splice continued lines before
# stripping comments so a continued // comment cannot supply a call. Ignore
# string and character literals too, including comment markers inside them.
helpers_have_callers() {
    local helpers rc
    helpers=$(extract_matches 'eigs_[a-z_]+_no_sigpipe' < "$ROOT/src/fsutil.h") || {
        rc=$?; echo "extract_matches on src/fsutil.h (awk) failed with exit $rc"; return "$rc"
    }
    if [ -z "$helpers" ]; then echo "no *_no_sigpipe helper declared in src/fsutil.h"; return 1; fi
    python3 - "$ROOT" "$helpers" <<'PYTHON'
from pathlib import Path
import re
import sys

root = Path(sys.argv[1])
callers = {name: [] for name in sys.argv[2].splitlines()}
skip = re.compile(r"""//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'""", re.S)
for path in sorted((root / "src").rglob("*.c")):
    if path == root / "src/fsutil.c":
        continue
    code = skip.sub(" ", path.read_text().replace("\\\n", ""))
    for name in callers:
        if re.search(r"\b" + re.escape(name) + r"\s*\(", code):
            callers[name].append(str(path.relative_to(root)))
for name, files in callers.items():
    print(name + ":", "called from " + " ".join(files) if files else "no caller in src/ outside its definition")
sys.exit(0 if all(callers.values()) else 1)
PYTHON
}
# The embedding contract names every src/ file that controls SIGPIPE, in a
# "### SIGPIPE" subsection under "## Threading and re-entrancy" (#1607).
boundary_documented() {
    local doc="$ROOT/docs/reference/EMBEDDING.md" section file site path sites=0 status=0
    section=$(awk -v under='## Threading and re-entrancy' '/^##/ && on { exit } /^## / { top = $0 } /^### SIGPIPE$/ && top == under { on = 1; next } on' "$doc") || {
        local section_rc=$?
        echo "awk reading $doc failed with exit $section_rc"; return "$section_rc"
    }
    if [ -z "$section" ]; then
        echo "docs/reference/EMBEDDING.md: no '### SIGPIPE' subsection under '## Threading and re-entrancy'"
        return 1
    fi
    for file in "$ROOT"/src/*.c "$ROOT"/src/*/*.c "$ROOT"/src/*/*/*.c; do
        [ -f "$file" ] && grep -qE 'SIGPIPE|MSG_NOSIGNAL|NOSIGPIPE|_no_sigpipe' "$file" || continue
        sites=$((sites + 1))
        site=${file#"$ROOT"/}
        if grep -qF "$site" <<< "$section"; then echo "names $site"
        else echo "docs/reference/EMBEDDING.md SIGPIPE subsection does not name $site"; status=1; fi
    done
    if [ "$sites" -eq 0 ]; then echo "no src/ file mentions SIGPIPE: the scan found nothing"; status=1; fi
    local named=0 paths rc
    paths=$(extract_matches 'src/[A-Za-z0-9_/]+[.][ch]' <<< "$section") || {
        rc=$?; echo "extract_matches on SIGPIPE subsection (awk) failed with exit $rc"; return "$rc"
    }
    for path in $paths; do
        named=$((named + 1))
        [ -f "$ROOT/$path" ] || { echo "docs/reference/EMBEDDING.md SIGPIPE subsection names missing $path"; status=1; }
    done
    # Found nothing is a failure, not a pass: the subsection names files by
    # path, so an extraction that returns none measured nothing.
    if [ "$named" -eq 0 ]; then echo "no src/ path extracted from the SIGPIPE subsection: the scan found nothing"; status=1; fi
    return $status
}
row 'every SIGPIPE helper in src/fsutil.h has a caller' helpers_have_callers
row 'EMBEDDING.md names every src/ file that controls SIGPIPE' boundary_documented
row 'socket sends preserve handler, mask, pending state and errno' "$ROOT/build/$variant/test_sigpipe_contract" send
row 'exec_capture preserves the host SIGPIPE handler' "$ROOT/build/$variant/test_sigpipe_contract" exec_capture
row 'http_early_bind preserves the host SIGPIPE handler' "$ROOT/build/$http_variant/test_sigpipe_contract" early
row 'http_serve preserves the host SIGPIPE handler after a real response' "$ROOT/build/$http_variant/test_sigpipe_contract" serve
row 'net_send to a reset peer preserves handler, mask and pending state' "$ROOT/build/$http_variant/test_sigpipe_contract" net_send

# A reader closed BEFORE launching the program makes one ordinary print
# sufficient. Python itself ignores SIGPIPE; restore_signals selects the Unix
# default or the inherited ignored disposition without a pipeline timing race.
for mode in positive plain-default plain-ignore spawn-ignore; do
    row "bounded print control: $mode" python3 - "$EIGS" "$mode" <<'PY'
import os
import signal
import subprocess
import sys

binary, mode = sys.argv[1:]
source = 'print of "ok"\n'
ignored = mode in ('plain-ignore', 'spawn-ignore')
if mode == 'spawn-ignore':
    source = ('r is exec_capture of ["printf", "captured"]\n'
              'assert of [r[0] == 0 and r[1] == "captured", "exec_capture failed"]\n'
              + source)
if mode == 'positive':
    result = subprocess.run([binary, '-e', source], stdout=subprocess.PIPE,
                            stderr=subprocess.PIPE, timeout=10)
    ok = result.returncode == 0 and result.stdout == b'ok\n' and not result.stderr
else:
    reader, writer = os.pipe()
    os.close(reader)
    try:
        result = subprocess.run([binary, '-e', source], stdout=writer,
                                stderr=subprocess.PIPE, timeout=10,
                                restore_signals=not ignored)
    finally:
        os.close(writer)
    if ignored:
        ok = result.returncode > 0 and b'print: stdout write failed:' in result.stderr
    else:
        ok = result.returncode == -signal.SIGPIPE
sys.stdout.write('print control rc=%d\n' % result.returncode)
sys.stdout.flush()
sys.stdout.buffer.write(result.stderr)
sys.exit(0 if ok else 1)
PY
done
echo "SIGPIPE contract: $pass passed, $fail failed (11 declared)"
[ "$pass" -eq 11 ] && [ "$fail" -eq 0 ]
