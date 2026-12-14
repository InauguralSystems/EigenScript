#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
EIGS=${EIGS:-"$ROOT/src/eigenscript"}
TMP=${TMPDIR:-/tmp}/eigs-sandbox-source-$$
trap 'rm -rf "$TMP"' EXIT HUP INT TERM
mkdir -p "$TMP"

python3 - "$TMP/cases.eigs" <<'PY'
import json, sys
flat = "".join(f"x is {i}\n" for i in range(30000))
deep = "x is " + "(" * 5000 + "1" + ")" * 5000 + "\n"
with open(sys.argv[1], "w", encoding="utf-8") as f:
    f.write('a is sandbox_run of [%s, 1000, 2097152, 10000]\n' % json.dumps(flat))
    f.write('print of (a.ok == false and a.error.kind == "sandbox")\n')
    f.write('b is sandbox_run of [%s, 1000, 4194304, 10000]\n' % json.dumps(deep))
    f.write('print of (b.ok == false and (b.error.kind == "parse" or b.error.kind == "sandbox"))\n')
PY

out=$($EIGS "$TMP/cases.eigs" 2>&1)
[ "$out" = "true
true" ] || { printf '%s\n' "$out"; exit 1; }
# Run each large source in a fresh process. The host reads the file as
# data so its own parser does not build a second copy of the guest AST.
python3 - "$TMP" "$EIGS" <<'PYTEST'
import json, pathlib, resource, subprocess, sys
root = pathlib.Path(sys.argv[1])
guest = root / "guest.txt"
driver = root / "driver.eigs"
for name, source, cap in [
    ("constants", "xs is [" + ",".join(f'"s{i}"' for i in range(300000)) + "]\nprint of len of xs\n", None),
    ("flat", "".join(f'x is "s{i}"\n' for i in range(300000)) + "print of x\n", None),
    ("depth", "(" * 100000 + "1" + ")" * 100000, None),
    ("dense", "a\n" * 1000000, 257048576),
]:
    guest.write_text(source)
    args = "" if cap is None else f", 1000, {cap}"
    driver.write_text(f's is read_text of {json.dumps(str(guest))}\nr is sandbox_run of [s{args}]\nprint of r.error.kind\n')
    run = subprocess.run([sys.argv[2], str(driver)], capture_output=True, timeout=90)
    expected = b"parse\n" if name == "depth" else b"sandbox\n"
    if run.returncode or run.stdout != expected or run.stderr:
        raise SystemExit(f"{name}: {run.returncode} {run.stdout!r} {run.stderr!r}")
    rss = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    if sys.platform != "darwin":
        rss *= 1024
    print(f"{name}: {len(source)} bytes, peak child RSS so far {rss}")
    if name != "dense" and rss > 256 * 1024 * 1024:
        raise SystemExit("source refusal exceeded default byte limit")
PYTEST
printf '%s\n' "PASS: pathological sandbox source"
