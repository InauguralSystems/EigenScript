#!/bin/bash
# Library headings are maintained separately from generated builtin entries.
set -eu
export PYTHONPATH="$(cd "$(dirname "$0")" && pwd)"
cd "$(dirname "$0")/.."
check_lib_modules() {
    local rc=0 stem
    for m in lib/*.eigs; do
        stem=$(basename "$m" .eigs)
        if ! grep -q "lib/$stem" docs/reference/STDLIB.md; then
            echo "UNDOCUMENTED MODULE: lib/$stem has no docs/reference/STDLIB.md heading"
            rc=1
        fi
    done
    # No module may have more than one '### lib/<name>' heading — the index was
    # once assembled from two overlapping regions and four modules shipped twice.
    local dups
    dups=$(grep -oE '^### lib/[a-zA-Z0-9_]+\.eigs' docs/reference/STDLIB.md | sort | uniq -d)
    if [ -n "$dups" ]; then
        echo "DUPLICATE STDLIB.md entries (each module heading must appear once):"
        echo "$dups" | sed 's/^### /  - /'
        rc=1
    fi
    return $rc
}

check_admissions() {
    python3 -B - <<'PYTHON'
from hashlib import sha256
from pathlib import Path
import re
import sys
from api_reference import REGISTER, EXTENSION, module_dispositions

try:
    modules, _ = module_dispositions(Path('.'))
except ValueError as error:
    sys.exit(str(error))
text = Path('docs/design/stdlib-dispositions.md').read_text().split('## Builtin admissions\n', 1)[-1]
seed = text.partition('```text\n')[2].partition('```')[0].split()
# Adding to the baseline would silently bypass the rationale requirement.
if sha256(' '.join(seed).encode()).hexdigest() != '8ff3f1f4fba199237eb1ba6ffc5668ca1bab7b537bc9a6b8eea690eff41d1e28':
    sys.exit('builtin baseline changed: append a reasoned admission instead')
allowed = set(seed)
for name in re.findall(r'^\| `(\w+)` \| [^|\n]*[^|\s] +\|$', text, re.M):
    if name in allowed:
        sys.exit('duplicate builtin admission: ' + name)
    allowed.add(name)
names = set()
for path in [*Path('src').glob('*.c'), Path('src/ext_names.h')]:
    pattern = EXTENSION if path.suffix == '.h' else REGISTER
    for line in path.read_text().splitlines():
        match = pattern.match(line)
        if match:
            names.add(match[1])
if not names:
    sys.exit('no builtin registrations')
if names - allowed:
    sys.exit('missing builtin core reason: ' + ', '.join(sorted(names - allowed)))
print(f'stdlib admissions: {len(modules)} modules, {len(names)} builtins')
PYTHON
}

if [ "${1:-}" = --selftest ]; then
    work=$(mktemp -d)
    trap 'rm -rf "$work"' EXIT
    mkdir -p "$work"/{lib,src,docs/reference,docs/design}
    table=docs/design/stdlib-dispositions.md
    cp "$table" "$work/$table"
    cp lib/*.eigs "$work/lib/"
    cp docs/reference/STDLIB.md "$work/docs/reference/"
    cp src/ext_names.h "$work/src/"
    cd "$work"
    check_admissions
    touch lib/sample.eigs
    if check_lib_modules; then exit 1; fi
    echo '### lib/sample.eigs' >> docs/reference/STDLIB.md
    check_lib_modules
    if check_admissions; then exit 1; fi
    echo '| `sample` | Core | 1 | KEEP | CLI entry point. |' >> "$table"
    check_admissions
    echo 'env_set_local_owned(env, "sample_fn", make_builtin(test));' > src/sample.c
    if check_admissions; then exit 1; fi
    echo '| `sample_fn` | Required by the evaluator. |' >> "$table"
    check_admissions
    echo 'SELFTEST OK: module heading, disposition and builtin admission'
    exit 0
fi
check_lib_modules
check_admissions
