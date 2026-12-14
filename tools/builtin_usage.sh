#!/bin/bash
# Count consumer files that refer to each registered EigenScript builtin.
# Each consumer is searched at its fetched remote default branch (origin/HEAD,
# falling back to origin/main), not its possibly stale local working tree.
# Usage: tools/builtin_usage.sh DIRECTORY [DIRECTORY ...]
set -eu
# --modules counts distinct importing files per module. Only static, literal
# loads can be resolved here. Search beside the importer and at project root
# before crediting the stdlib. CLI entry points count as one host caller.
if [ "${1:-}" = --modules ]; then
    shift
    exec python3 - "$(dirname "$0")/../lib" "$@" <<'PY'
from collections import Counter
from pathlib import Path, PurePosixPath
import re
import subprocess
import sys

token = re.compile(r'''\#[^\n]*|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\bimport\s+(\w+)|\bload_file\s+of\s+(?:\(\s*)*(?:\[\s*)?(?:\(\s*)*"((?:lib/)?\w+\.eigs)"''')

def shadowed(file, path, paths):
    if str(file.parent / path) in paths:
        return True
    for parent in file.parents:
        if '/' not in path:
            package = parent / 'eigs_modules' / PurePosixPath(path).stem / path
            if str(package) in paths:
                return True
        if str(parent / 'eigs.json') in paths:
            return str(parent / path) in paths
    return path in paths

def imports(source, file, paths):
    for match in token.finditer(source):
        name, literal = match.groups()
        if not (name or literal):
            continue
        options = [literal] if literal else [name + '.eigs', 'lib/' + name + '.eigs']
        if not any(shadowed(file, p, paths) for p in options):
            yield PurePosixPath(options[0]).stem

if sys.argv[2:] == ['--selftest']:
    for text, paths, expected in [
        ('import json', set(), ['json']),
        ('import json', {'src/json.eigs'}, []),
        ('import json', {'eigs_modules/json/json.eigs'}, []),
        ('load_file of ["lib/json.eigs"]', set(), ['json']),
        ('load_file of (("lib/json.eigs"))', set(), ['json']),
        ('# import json\nprint of "import json"', set(), []),
        ('load_file of "lib/json.eigs"', set(), ['json']),
    ]:
        if list(imports(text, PurePosixPath('src/app.eigs'), paths)) != expected:
            sys.exit('wrong import classification: ' + text)
    nested = PurePosixPath('apps/service/src/app.eigs')
    paths = {'apps/service/eigs.json', 'apps/service/json.eigs'}
    if list(imports('import json', nested, paths)):
        sys.exit('missed nearest project shadow')
    print('module census: 8 controls passed')
    sys.exit()
if not sys.argv[2:]:
    sys.exit('usage: builtin_usage.sh --modules DIRECTORY ...')
counts = Counter(pkg=1, test_runner=1)
excluded = {'tests', 'test', 'examples', 'vendor', 'vendored', 'third_party',
            'EigenScript', 'eigs_modules'}
for checkout in sys.argv[2:]:
    def git(*args):
        return subprocess.check_output(['git', '-C', checkout, *args]).decode()
    if Path(checkout).resolve() == Path(sys.argv[1]).resolve().parent:
        continue
    try:
        ref = git('symbolic-ref', '--quiet', 'refs/remotes/origin/HEAD').strip()
    except subprocess.CalledProcessError:
        ref = 'origin/main'
    rev = git('rev-parse', '--verify', ref + '^{commit}').strip()
    print(checkout, rev, file=sys.stderr)
    paths = set(git('ls-tree', '-rz', '--name-only', rev).split('\0'))
    for path in sorted(paths):
        file = PurePosixPath(path)
        if file.suffix != '.eigs' or excluded.intersection(file.parts[:-1]):
            continue
        if file.parts[0].startswith('test') and len(file.parts) > 1:
            continue
        counts.update(set(imports(git('show', rev + ':' + path), file, paths)))
modules = sorted(Path(sys.argv[1]).glob('*.eigs'))
if not modules:
    sys.exit('no library modules')
for module in modules:
    print(counts[module.stem], module.stem)
print('examined=' + str(len(modules)))
PY
fi
if [ "$#" -eq 0 ]; then
    echo "usage: $0 DIRECTORY [DIRECTORY ...]" >&2
    exit 2
fi
ROOT=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
TMP_NAMES=$(mktemp)
TMP_FILES=$(mktemp)
trap 'rm -f "$TMP_NAMES" "$TMP_FILES"' EXIT HUP INT TERM
sed -n 's/.*env_set_local_owned(env, "\([A-Za-z_][A-Za-z0-9_]*\)", make_builtin.*/\1/p' "$ROOT"/src/*.c | LC_ALL=C sort -u > "$TMP_NAMES"
for checkout do
    ref=$(git -C "$checkout" symbolic-ref --quiet --short refs/remotes/origin/HEAD 2>/dev/null || true)
    if [ -z "$ref" ]; then
        ref=origin/main
    fi
    if ! git -C "$checkout" rev-parse --verify --quiet "$ref^{commit}" >/dev/null; then
        echo "$0: $checkout has no fetched $ref" >&2
        exit 1
    fi
    printf '%s|%s\n' "$checkout" "$ref"
done > "$TMP_FILES"
while IFS= read -r name; do
    count=0
    while IFS='|' read -r checkout ref; do
        matches=$(git -C "$checkout" grep -lw -e "$name" "$ref" -- '*.eigs' \
            ':(exclude)tests/**' ':(exclude)test/**' ':(exclude)test*/**' \
            ':(exclude)examples/**' ':(exclude)vendor/**' ':(exclude)vendored/**' \
            ':(exclude)third_party/**' ':(exclude)EigenScript/**' 2>/dev/null || true)
        if [ -n "$matches" ]; then
            files=$(printf '%s\n' "$matches" | wc -l | tr -d ' ')
            count=$((count + files))
        fi
    done < "$TMP_FILES"
    printf '%d %s\n' "$count" "$name"
done < "$TMP_NAMES"
