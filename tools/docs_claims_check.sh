#!/usr/bin/env bash
# Front-door documentation references, checked against the sources that own them.
# The removed-text check refuses the six stored texts when one is put back whole.
# Its specification is the removed-text-found-*, removed-text-not-found-*, and
# removed-text-scope-* self-test cases.
# Those cases are the specification.
cd "$(dirname "$0")/.." || exit 1
exec python3 - "$@" <<'PY'
import collections
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import sys
import tempfile

DOCS = ('README.md docs/llms.txt CLAUDE.md docs/internals/ARCHITECTURE.md '
        'docs/reference/BUILTINS.md docs/reference/CONCURRENCY.md ROADMAP.md docs/internals/CI.md docs/internals/INSTRUMENTS.md').split()
EXTRA_PATH_DOCS = ['docs/reference/SPEC.md', 'docs/guide/COMPARISON.md']
POP = Path('tools/docs_claims_populations.txt')
RELEASE_RECORD = re.compile(r'release-reviews/v[0-9]+\.[0-9]+\.[0-9]+\.md')
EXEMPT_FLAGS = {'docs/internals/CI.md', 'docs/internals/INSTRUMENTS.md'}  # This page documents other command-line tools.
SEGMENTS = ('src lib tests tools docs examples editors bench fuzz web reports changes spec '
            '.github .claude .devcontainer').split()
TARGET_PROSE = {'sure', 'it', 'them', 'the', 'a', 'an', 'this', 'that', 'your',
                'no', 'sense', 'one', 'more', 'up', 'do', 'for', 'use', 'room'}
META_LINES = {
    '  EVERY count — `f of []` zero args, `f of [x]` one arg (the element,',
    '  not the list), `f of [a, b]` two. To pass a literal list whole,',
    '  parenthesise (#355): `f of ([x])`. Lint W017 flags the 1-element bare',
    '  callee re-collects a 2+-element arg list WHOLE (`one of [5, 6]` binds',
}
NEGATIVE_FAMILY_LINES = {
    ('docs/reference/BUILTINS.md', 'drain. UDP is not yet exposed.'),
    ('ROADMAP.md', "  shipped: #414's title says TCP/UDP, and UDP is not exposed — see"),
}
errors = []
counts = collections.Counter()
found = {}


def red(message):
    errors.append(message)
    print('RED:', message)


def run(*argv, timeout=45):
    p = subprocess.run(argv, text=True, stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, timeout=timeout)
    if p.returncode or p.stderr:
        red(f"{' '.join(argv)} failed (rc={p.returncode}): {p.stderr.strip()}")
    return p.stdout


def matches(pattern, line):
    # Equivalent to the old dc_extract loop, including multiple hits per line.
    return [m.group() for m in re.finditer(pattern, line)]


def record(kind, file, n):
    found[kind, Path(file).name] = n
    counts[kind] += n
    print(f'  population {file}: {n} {kind.lower()} reference(s)')


# #1051: a hand-typed inventory count ("The 76 modules in `lib/`") went stale.
# #1309 took counts out of these pages; this keeps them out. The text is
# scanned with line breaks folded, so a count wrapped across lines is seen.
# Two+ digits: an inventory count, not semantics ("a 1-parameter function").
# History pages (ROADMAP Completed, docs/internals/CI.md, CLAUDE.md's DMG incident) keep
# their measurements.
COUNT_DOCS = 'README.md docs/llms.txt docs/reference/SPEC.md docs/guide/COMPARISON.md docs/internals/ARCHITECTURE.md'.split()
COUNT_RE = re.compile(r'(?<![\w.])\**~?\d[\d,]*\d\+?\**(?:-| +)(?:[\w`/()*.+-]+ +){0,2}?'
                      r'(?:modules?|builtins?|widgets?|node types?|opcodes?|functions?|librar(?:y|ies)'
                      r'|examples?|tests?|checks?|files?|rows?|diagnostic codes?|lint rules?)\b', re.I)


def derived_counts():
    examined = 0
    for file in COUNT_DOCS:
        text = Path(file).read_text(encoding='utf-8')
        examined += 1
        for m in COUNT_RE.finditer(re.sub(r'\s', ' ', text)):
            line = text.count('\n', 0, m.start()) + 1
            red(f'{file}:{line}: hand-typed count "{" ".join(m.group().split())}"; point to its '
                'source (eigenscript --api, CHANGELOG.md) instead (#1051)')
    print(f'  COUNTS: examined {examined} front-door page(s)')
    if examined == 0:
        red('COUNTS examined 0')


def strict_opt_in_wording():
    """Keep graphics/audio argument prose aligned with #2439's split defaults.

    Unset EIGS_STRICT enables argument guards while leaving arithmetic traps
    off. Numeric N5/Q7 validation remains separate from legacy stand-ins.
    """
    stale_opt_in = re.compile(r'`EIGS_STRICT=1` opts into catchable errors for non-finite\s+arithmetic and invalid argument types; (?:by default|it is off by default)', re.I)
    for file in ('README.md', *[str(p) for p in sorted(Path('docs').rglob('*.md'))], 'docs/llms.txt'):
        prose = Path(file).read_text(encoding='utf-8')
        if stale_opt_in.search(prose):
            red(f'{file}: says EIGS_STRICT=1 opts into invalid-argument errors; unset already enables guards (#2439)')

    text = Path('docs/reference/BUILTINS.md').read_text(encoding='utf-8')
    quiet_default = re.compile(
        r'\b(?:answers?|stays?)\s+quiet(?:ly)?\s+by\s+default\b|'
        r'\bstrict\s+mode\s+is\s+off\s+by\s+default\s+for\s+bad\s+arguments\b|'
        r'\bby\s+default\s+or\s+under\s+`?EIGS_STRICT=0`?', re.I)
    lines = text.splitlines()
    for lineno, line in enumerate(lines, 1):
        if quiet_default.search(line):
            red(f'docs/reference/BUILTINS.md:{lineno}: describes argument guards as quiet by default; '
                'unset EIGS_STRICT enables guards (#2439)')
    print(f'  STRICT OPT-IN ROWS: examined {len(lines)} line(s)')
    if not lines:
        red('STRICT OPT-IN ROWS examined 0 lines')
    headings = ('Graphics (SDL2) Extension', 'Audio (additional)')
    sections = collections.defaultdict(list)
    for match in re.finditer(r'^## ([^\n]+)\n(.*?)(?=^## |\Z)', text, re.M | re.S):
        if match[1] in headings:
            sections[match[1]].append(match[2])
    examined = 0
    for heading in headings:
        if len(sections[heading]) != 1:
            red(f'docs/reference/BUILTINS.md: strict-opt-in section {heading!r} must exist exactly once')
            continue
        examined += 1
        section = sections[heading][0]
        if heading == headings[0]:
            paragraph = re.search(r'\*\*Wrong-typed and wrong-arity arguments \(#1007\)\.\*\*(.*?)(?=\n\n|\Z)', section, re.S)
            if not paragraph:
                red('docs/reference/BUILTINS.md: gfx wrong-argument paragraph is missing')
            elif ('`EIGS_STRICT=1`' not in paragraph[1] or
                  '`EIGS_STRICT=0`' not in paragraph[1] or
                  not re.search(r'\bunset\b', paragraph[1], re.I)):
                red('docs/reference/BUILTINS.md: gfx paragraph must name unset guards, explicit '
                    'EIGS_STRICT=1 raises, and EIGS_STRICT=0 stand-ins (#2439)')
    print(f'  STRICT OPT-IN: examined {examined} section(s), declared {len(headings)}')


def stale_guard_state_wording():
    """Reject two-state wording that makes argument guards opt-in."""
    guard = (r'(?:argument|wrong[- ]type|wrong[- ]arity|non[- ]?(?:numeric|string|number|list)|'
             r'short|surplus|additional list item|fixed[- ]shape|optional[- ]shape)')
    condition = (r'(?:raises?|rejects?|refused).{0,120}(?:under|with)\s+`EIGS_STRICT=1`|'
                 r'(?:raises?|rejects?).{0,120}\bin strict mode\b|'
                 r'(?:under|with)\s+`EIGS_STRICT=1`.{0,80}(?:raises?|rejects?|refused)|'
                 r'\bin strict mode\b.{0,80}(?:raises?|rejects?)')
    stale = re.compile(rf'(?:{guard}).{{0,240}}(?:{condition})|'
                       rf'(?:{condition}).{{0,240}}(?:{guard})', re.I | re.S)
    files = ('README.md', *[str(p) for p in sorted(Path('docs').rglob('*.md'))],
             'docs/llms.txt')
    examined = hits = 0
    for file in files:
        prose = Path(file).read_text(encoding='utf-8')
        # Markdown block boundaries are prose boundaries.  In particular, a
        # table row without a full stop must not consume the paragraph below.
        bounded = re.sub(r'(^#{1,6} .*$|^\s*[|].*[|]\s*$)', r'\n\1\n', prose, flags=re.M)
        blocks = re.split(r'\n[ \t]*\n', bounded)
        for sentence in (s for block in blocks for s in
                         re.split(r'(?<=[.!?])(?:\s+|(?=\s*\|))', block)):
            examined += 1
            if stale.search(sentence):
                hits += 1
                line = prose.count('\n', 0, prose.find(sentence)) + 1
                red(f'{file}:{line}: makes an argument guard conditional on '
                    'EIGS_STRICT=1 or strict mode; say by default or unless '
                    'EIGS_STRICT=0 (#2439)')
    print(f'  STALE GUARD STATE WORDING: examined {examined} sentence(s), {hits} hit(s)')
    if not examined:
        red('STALE GUARD STATE WORDING examined 0 sentences')


REMOVED_STRICT_SENTENCES = (
    ('README.md', '''Set `EIGS_STRICT=1` to opt into catchable errors for
non-finite arithmetic results and wrong-typed builtin arguments; it is off
by default.'''),
    ('docs/llms.txt', '''  Strict mode is opt-in: `EIGS_STRICT=1` traps non-finite arithmetic
  results, wrong-typed builtin arguments (`abs of "x"`) and malformed
  `json_path` documents with catchable errors. With the variable unset or
  set to `0`, arithmetic keeps its IEEE results and the legacy argument
  stand-ins remain (`abs of "x"` is `0.0`).'''),
    ('docs/explanation/SYNTAX.md', '''`EIGS_STRICT=1` opts into catchable errors for non-finite
arithmetic and invalid argument types; by default IEEE arithmetic results
remain values.'''),
    ('docs/reference/SPEC.md', '''  `EIGS_STRICT=1` opts into catchable errors for non-finite arithmetic and
  invalid argument types; it is off by default.'''),
    ('docs/guide/COMPARISON.md', '''`EIGS_STRICT=1` opts into catchable errors for non-finite arithmetic and
wrong-typed builtin arguments; strict mode is off by default.'''),
    ('docs/reference/BUILTINS.md', '''> **Strict mode is opt-in (`EIGS_STRICT=1`).** It traps non-finite arithmetic
> results and enables strict argument guards. By default arithmetic preserves
> IEEE values; rows with argument-type stand-ins state those results (`0`, `""`,
> `[]`, `-1`, or another value) explicitly.
> Documented answers for valid-but-absent input (`index_of` miss `-1`,
> `file_exists` of a missing path `0`) are the same in both modes
> (docs/reference/SPEC.md, *Strict mode*).'''),
)


def removed_strict_sentences():
    """Reject a removed #2439 text that reappears whole (the cases the header names specify it)."""
    files = ('README.md', *[str(p) for p in sorted(Path('docs').rglob('*.md'))],
             'docs/llms.txt')

    def words_and_lines(prose):
        words = []
        lines = []
        for lineno, line in enumerate(prose.splitlines(), 1):
            line = re.sub(r'^(?:> | {2})', '', line)
            tokens = line.split()
            words.extend(tokens)
            lines.extend([lineno] * len(tokens))
        return words, lines

    # A text is examined in a file when its comparison runs there.  A file whose plain
    # whitespace split has fewer tokens than the text cannot hold it and is counted apart;
    # that split is not the one compared, so an emptied haystack cannot pass as short.
    examined = short = 0
    hits = 0
    for file in files:
        prose = Path(file).read_text(encoding='utf-8')
        words, lines = words_and_lines(prose)
        for _origin, removed in REMOVED_STRICT_SENTENCES:
            needle, _ = words_and_lines(removed)
            width = len(needle)
            if len(prose.split()) < width:
                short += 1
                continue
            compared = False
            for start in range(len(words) - width + 1):
                compared = True
                if words[start:start + width] != needle:
                    continue
                hits += 1
                preview = ' '.join(needle[:6])
                red(f'{file}:{lines[start]}: removed text reappeared: {preview} (#2439)')
            examined += compared
    print(f'  REMOVED TEXTS: examined {examined} text(s) in {len(files)} file(s), '
          f'{short} shorter than the text, {hits} hit(s)')
    expected = len(REMOVED_STRICT_SENTENCES) * len(files) - short
    if examined != expected or not files:
        red(f'REMOVED TEXTS examined {examined} text(s), expected {expected}')

def bool_result_wording():
    """Reject numeric result prose for builtins whose C constructors are bool.

    The implementation, rather than a second hand-maintained type list, owns
    the classification: a builtin is in the population when its function body
    constructs bool values and constructs no numeric values.  This deliberately
    narrow rule does not guess about helpers with mixed/dynamic return kinds.
    """
    sources = sorted(Path('src').glob('*.c'))
    bools = set()
    function_re = re.compile(r'Value\*\s+builtin_([A-Za-z0-9_]+)\s*\([^)]*\)\s*\{')
    for path in sources:
        source = path.read_text(encoding='utf-8')
        for match in function_re.finditer(source):
            depth = 1
            end = match.end()
            while end < len(source) and depth:
                depth += (source[end] == '{') - (source[end] == '}')
                end += 1
            body = source[match.end():end]
            # make_float too: phase 2 (#1758) replaces make_num with make_int/make_float.
            if 'make_bool(' in body and not re.search(r'make_(?:num|int|float)\s*\(', body):
                bools.add(match[1])

    # Result verbs keep numeric examples/ranges out of the claim population.
    numeric_result = re.compile(
        r'\b(?:returns?|answers?)\s+`?[01]`?\b|'
        r'(?:→|->)\s*`?[01]`?\b|'
        r'`?[01]`?\s+(?:if|while|on\s+(?:success|failure))\b', re.I)
    examined = hits = 0
    for file in ('docs/reference/BUILTINS.md', 'src/lsp_builtin_index.h'):
        for lineno, line in enumerate(Path(file).read_text(encoding='utf-8').splitlines(), 1):
            if file.endswith('.md'):
                match = re.match(r'^\|\s*`([A-Za-z0-9_]+)`\s*\|', line)
            else:
                match = re.match(r'^\s*\{"([A-Za-z0-9_]+)",', line)
            if not match or match[1] not in bools:
                continue
            examined += 1
            claim = numeric_result.search(line)
            if claim:
                hits += 1
                red(f'{file}:{lineno}: bool builtin {match[1]} has numeric result claim '
                    f'{claim.group()!r}; say true/false (#1945)')
    print(f'  BOOL RESULT WORDING: {len(bools)} constructor-derived bool builtin(s), '
          f'{examined} documented row/hover entrie(s), {hits} hit(s)')
    if not bools or not examined:
        red('BOOL RESULT WORDING population is empty')


def check_floors():
    declared = {}
    for row in POP.read_text().splitlines():
        if not row or row.startswith('#'):
            continue
        kind, file, floor = row.split('|')
        key = kind, Path(file).name
        if key in declared:
            red(f'duplicate population row {kind}/{file}')
        declared[key] = int(floor)
    for key, floor in declared.items():
        if key not in found:
            red(f'declared population {key} was never visited')
        elif found[key] < floor:
            red(f'{key} found {found[key]}, below floor {floor}')
    for key in found:
        if key not in declared:
            red(f'{key} has no population row')
    if not declared:
        red('population table is empty')


def source_and_products():
    tracked = set(run('git', '-c', 'safe.directory=*', 'ls-files').splitlines())
    if not tracked:
        red('git ls-files returned no source paths')
    top = {p.split('/')[0] for p in tracked if '/' in p}
    for name in sorted(top - set(SEGMENTS)):
        red(f'top-level source directory {name} is outside PATHS scan')
    # GNU Make versions may warn while still producing a usable database.
    probe = subprocess.run(('make', '-p', '-n', '--no-builtin-rules'),
                           text=True, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=45)
    db = probe.stdout
    if not db:
        red(f'make produced no database: {probe.stderr.strip()}')
    elif probe.stderr:
        print(f'  NOTE: make database warning: {probe.stderr.strip()[:300]}')
    products = set()
    for line in db.splitlines():
        m = re.match(r'^([^ \t#.=][^ \t=]*):(?:[^=]|$)', line)
        if m and '/' in m[1] and not re.search(r'[$%]', m[1]):
            products.add(m[1])
    variables = dict(re.findall(r'^([A-Za-z_][A-Za-z0-9_]*) := ([^ ]+)$',
                                db, re.M))
    if not variables:
        variables = dict(re.findall(r'^([A-Za-z_][A-Za-z0-9_]*) := ([^ ]+)$',
                                    Path('Makefile').read_text(), re.M))
    for m in re.finditer(r'-o +[^ ]+|ln -f +[^ ]+ +[^ ]+|cp +[^ ]+ +[^ ]+',
                         Path('Makefile').read_text()):
        output = m.group().split()[-1]
        output = re.sub(r'\$\(([A-Za-z_][A-Za-z0-9_]*)\)',
                        lambda v: variables.get(v[1], v[0]), output)
        if '/' in output and not re.search(r'[$%]', output):
            products.add(output)
    if len(products) < 20:
        red(f'make producer set has only {len(products)} paths')
    return tracked, products


def link_target(file, path):
    return os.path.normpath(Path(file).parent / path)


def paths(docs, tracked, products):
    pat = r'`(?:' + '|'.join(map(re.escape, SEGMENTS)) + r')/[A-Za-z0-9_.*/-]*`'
    inline = r'\]\([A-Za-z0-9_./#-]+\)'
    reference = r'^\[[A-Za-z0-9_.-]+\]: +[A-Za-z0-9_./#-]+'
    for file in docs:
        n = 0
        for lineno, line in enumerate(Path(file).read_text().splitlines(), 1):
            refs = [(x[1:-1], False) for x in matches(pat, line)]
            refs += [(x[2:-1], True) for x in matches(inline, line)]
            refs += [(x.split(':', 1)[1].strip(), True)
                     for x in matches(reference, line)]
            for path, link in refs:
                if link:
                    path = path.split('#', 1)[0]
                if not path or path.startswith(('http://', 'https://', 'mailto:')):
                    continue
                n += 1
                resolved = link_target(file, path) if link else path
                if '*' in resolved:
                    glob = re.compile('^' + re.escape(resolved).replace(r'\*', '[^/]*') + '$')
                    ok = any(glob.match(p) for p in tracked)
                else:
                    ok = (resolved == '.' or
                          (resolved in tracked and Path(resolved).exists()) or
                          resolved in products or
                          any(p.startswith(resolved.rstrip('/') + '/') for p in tracked))
                if not ok:
                    red(f'{file}:{lineno} references {resolved}, absent from git and make')
        record('PATHS', file, n)


def flags(docs, help_text):
    for file in docs:
        if file in EXEMPT_FLAGS:
            continue
        n = 0
        for lineno, line in enumerate(Path(file).read_text().splitlines(), 1):
            for flag in matches(r'--[a-z][a-z0-9-]*', line):
                n += 1
                if flag == '--rm' and 'docker run' in line:
                    continue
                if not re.search(r'(?<![a-z0-9-])' + re.escape(flag) +
                                 r'(?![a-z0-9-])', help_text):
                    red(f'{file}:{lineno} documents {flag}, absent from eigenscript --help')
        record('FLAGS', file, n)


def targets(docs):
    rules = set(re.findall(r'^([a-z][a-z0-9-]*):', Path('Makefile').read_text(), re.M))
    for file in docs:
        n = 0
        fenced = False
        for lineno, line in enumerate(Path(file).read_text().splitlines(), 1):
            if re.match(r'^\s*```', line):
                fenced = not fenced
                continue
            command_text = line if fenced else ' '.join(matches(r'`[^`]+`', line))
            for token in matches(r'make [a-z][a-z0-9-]*', command_text):
                target = token.split()[1]
                if target in TARGET_PROSE:
                    continue
                n += 1
                if target not in rules:
                    red(f'{file}:{lineno} documents make {target}, absent from Makefile')
        record('TARGETS', file, n)


def name_vocabulary(api):
    """Return the one vocabulary used for every documented `name of` call."""
    known = set()
    for line in api.splitlines():
        fields = line.split()
        if not fields:
            continue
        if fields[0] == 'builtin' and len(fields) > 1:
            known.add(fields[1])
        elif fields[0] == 'extension' and len(fields) > 2:
            known.add(fields[2])
        elif fields[0] == 'lib' and len(fields) > 1:
            name = fields[1].split('(', 1)[0]
            known.update((name, name.split('.', 1)[-1]))
    source = Path('src/eigenscript.c').read_text()
    pred = re.search(r'EIGS_PREDICATE_NAMES\[.*?\{(.*?)\};', source, re.S)
    if not pred:
        red('predicate vocabulary is missing')
    else:
        known.update(re.findall(r'"([a-z_]+)"', pred[1]))
    keywords = re.findall(r'strcmp\(word, "([a-z_]+)"\)', Path('src/lexer.c').read_text())
    if len(keywords) < 10:
        red('lexer keyword resolver has no population')
    known.update(keywords)
    known.update(('host_add', 'host_fn', 'fn',
                  'trajectory', 'observe', 'report', 'report_value', 'prev'))
    if not known:
        red('--api returned no names')
    return known


CALL_CLAIM = re.compile(r'`([a-z_][a-z_0-9.]*) of(?=[ `]|$)')


def names(docs, known, record_population=True):
    """Check document sets through one call matcher and one name vocabulary."""
    for file in docs:
        text = Path(file).read_text()
        local = set(re.findall(r'define ([a-z_][a-z_0-9]*)', text))
        local.update(re.findall(r'^ *([a-z_][a-z_0-9]*) is ', text, re.M))
        local.update(re.findall(r'`(?:local )?([a-z_][a-z_0-9]*) is ', text))
        local.update(re.findall(r'([a-z_][a-z_0-9]*)\(', text))
        n = 0
        for lineno, line in enumerate(text.splitlines(), 1):
            for match in CALL_CLAIM.finditer(line):
                name = match[1]
                n += 1
                # A qualified callee is a member of a runtime namespace, not
                # a global API claim, so its base cannot be checked here.
                if ('.' not in name and name not in known and name not in local and
                    not (file == 'CLAUDE.md' and line in META_LINES and
                         name in {'f', 'one'})):
                    red(f'{file}:{lineno} calls {name} of, absent from --api and local definitions')
        if record_population:
            record('NAMES', file, n)

def source_call_claims(known):
    """Check call claims in C comments and compiler comparisons."""
    examined = 0
    # A leading C signature/Usage comment asserts a builtin surface. A compiler
    # comparison against a call callee gives that surface special semantics.
    usage = re.compile(r'^\s*/\*\s*(?:Usage:\s*)?([a-z_][a-z_0-9]*) of(?:[ `]|$)')
    for path in (Path('src/builtins.c'), Path('src/compiler.c')):
        for lineno, line in enumerate(path.read_text().splitlines(), 1):
            for name in usage.findall(line):
                examined += 1
                if name not in known:
                    red(f'{path}:{lineno} documents {name} of, absent from public API')
    compiler = Path('src/compiler.c').read_text()
    for match in re.finditer(
            r'strcmp\((?:fn|callee)(?:_node)?->[^,]+, "([a-z_][a-z_0-9]*)"\)',
            compiler):
        name = match[1]
        examined += 1
        if name not in known:
            lineno = compiler.count('\n', 0, match.start()) + 1
            red(f'src/compiler.c:{lineno} scans for {name}, absent from public API')
    print(f'  SOURCE CALL CLAIMS: examined {examined} call claim(s)')
    if not examined:
        red('SOURCE CALL CLAIMS examined 0 call claims')


def builtin_families(docs, api):
    # A family mentioned in prose must have a public API marker. Negative
    # statements about an absent family are allowed only when they say so.
    names = set(api.split())
    families = {'udp': ('udp', re.compile(r'udp', re.I)),
                'tcp': ('net_', re.compile(r'tcp', re.I))}
    examined = 0
    for file in docs:
        for lineno, line in enumerate(Path(file).read_text().splitlines(), 1):
            for family, (marker, pattern) in families.items():
                hits = list(pattern.finditer(line))
                examined += len(hits)
                if hits and not any(marker in name for name in names):
                    if (file, line) not in NEGATIVE_FAMILY_LINES:
                        red(f'{file}:{lineno} names absent builtin family {family}')
    counts['BUILTIN FAMILIES'] = examined
    if examined < 9:
        red(f'BUILTIN FAMILIES examined {examined}, below floor 9')
    print(f'  BUILTIN FAMILIES: examined {examined}')


def stale_concurrency_claims():
    """Keep shipped cooperative-task scheduling documented as available."""
    file = 'docs/reference/BUILTINS.md'
    in_concurrency = False
    examined = 0
    for lineno, line in enumerate(Path(file).read_text().splitlines(), 1):
        if line == '## Concurrency':
            in_concurrency = True
            continue
        if in_concurrency and line.startswith('## '):
            break
        if in_concurrency and 'later increment' in line:
            examined += 1
            red(f'{file}:{lineno} describes shipped task scheduling as a later increment')
    print(f'  STALE CONCURRENCY CLAIMS: examined {examined} suspect line(s)')


def enrolment():
    table = Path('tests/test_doc_examples.py').read_text()
    population = re.search(r'^POPULATION = \{(.*?)^\}', table, re.M | re.S)
    if not population:
        red('doc example POPULATION table missing')
        return
    rows = set(re.findall(r'^ *"([^"]+)":', population[1], re.M))
    declared = {row.split('|')[1] for row in POP.read_text().splitlines()
                if row.startswith('DOC ENROLMENT|')}
    files = sorted(set(['README.md', 'docs/llms.txt', *map(str, Path('docs').rglob('*.md')),
                        *rows, *declared]))
    output = run('python3', 'tests/test_doc_examples.py', '--count', *files)
    answer = dict(row.split('\t') for row in output.splitlines())
    if len(answer) != len(files):
        red(f'doc fence count answered {len(answer)} of {len(files)} files')
    fenced = set()
    for file in files:
        if file not in answer:
            red(f'no doc fence count for {file}')
        elif int(answer[file]):
            fenced.add(file)
    for file in sorted(rows | declared | fenced):
        if file not in declared:
            red(f'{file} has no DOC ENROLMENT declaration')
        if file not in rows:
            red(f'{file} has no POPULATION row')
        if file not in fenced:
            red(f'{file} has no eigenscript fences')
        if file in fenced:
            record('DOC ENROLMENT', file, 1)
    if not fenced:
        red('DOC ENROLMENT examined 0 files')
    print(f'  DOC ENROLMENT: examined {len(fenced)}, declared {len(declared)}')


def stdlib_headings():
    text = Path('docs/reference/STDLIB.md').read_text()
    modules = list(Path('lib').glob('*.eigs'))
    if not modules:
        red('stdlib heading check examined 0 modules')
    for module in modules:
        if str(module) not in text:
            red(f'{module} has no docs/reference/STDLIB.md entry')
    print(f'  STDLIB headings: examined {len(modules)}')


def changelog_version():
    version = Path('VERSION').read_text().strip()
    if not version:
        red('VERSION is empty')
    elif not re.search(r'^## \[' + re.escape(version) + r'\]',
                       Path('CHANGELOG.md').read_text(), re.M):
        red(f'CHANGELOG.md has no [{version}] section for VERSION')
    print('  VERSION → CHANGELOG: examined 1')


def pages_sources():
    # GitHub Pages renders Markdown even without front matter. Other source
    # files (including HTML) opt in with a YAML front matter delimiter.
    for page in sorted(Path('docs').rglob('*')):
        # Jekyll reads _posts, including posts in a category subdirectory.
        if any(part.startswith(('.', '_')) and part != '_posts'
               for part in page.relative_to('docs').parts):
            continue
        if page.is_file():
            if page.suffix.lower() in ('.md', '.markdown', '.mkdown', '.mkdn', '.mkd'):
                yield page
            else:
                with page.open('rb') as src:
                    if src.readline(256).rstrip() == b'---':
                        yield page


def pages_liquid():
    # #2782: Jekyll runs Liquid even inside code spans and fences. For literal
    # markup, put the raw tags inside HTML comments mid-line so GitHub hides
    # them too: render a <!-- {% raw %} -->`{{template}}`<!-- {% endraw %} --> string.
    include = '{% include_relative README.md %}'
    token = re.compile(r'{%-?\s*(raw|endraw)\s*-?%}|' + re.escape(include) + r'|{{|{%')
    pages = 0
    for page in pages_sources():
        pages += 1
        source = page.read_text(encoding='utf-8')
        header = re.match(r'\A---[^\S\n]*\n.*?^(?:---|\.\.\.)[^\S\n]*$', source, re.M | re.S)
        raw_start = None
        for match in token.finditer(source, header.end() if header else 0):
            if raw_start is not None:
                if match[1] == 'endraw':
                    raw_start = None
            elif match[1] == 'raw':
                raw_start = match.start()
            elif page != Path('docs/index.md') or match[0] != include:
                line = source.count('\n', 0, match.start()) + 1
                red(f'{page}:{line}: unprotected Liquid {match[0]!r} (#2782)')
        if raw_start is not None:
            line = source.count('\n', 0, raw_start) + 1
            red(f'{page}:{line}: unclosed Liquid raw block (#2782)')
    print(f'  LIQUID: examined {pages} page(s)')
    if not pages:
        red('LIQUID examined 0 pages')


def selftest():
    root = Path.cwd()
    index = run('git', '-c', 'safe.directory=*', 'ls-files', '--stage')
    tracked = {row.split('\t', 1)[1] for row in index.splitlines()}
    content = set(DOCS) | {str(p) for p in Path('docs').rglob('*.md')}
    content.update(str(page) for page in pages_sources())
    content |= {str(p) for p in Path('lib').glob('*.eigs')}
    content |= {'Makefile', 'VERSION', 'CHANGELOG.md',
                'tools/docs_claims_check.sh', 'tools/docs_claims_populations.txt',
                'tools/lsp_builtin_index_sources.txt',
                'tools/werror_flags.txt', 'tests/test_doc_examples.py',
                'src/builtins.c', 'src/compiler.c', 'src/eigenscript.c',
                'src/lexer.c'}
    # bool_result_wording derives its population from implementation sources
    # and checks the generated hover index, so its isolated selftest needs the
    # same inputs as a real checkout rather than a hand-maintained subset.
    content |= {p for p in tracked if Path(p).match('src/*.c')}
    content.add('src/lsp_builtin_index.h')
    # PATHS reads existence, not contents, of referenced tracked paths.
    refs = set()
    pat = r'`(?:' + '|'.join(map(re.escape, SEGMENTS)) + r')/[A-Za-z0-9_.*/-]*`'
    for file in DOCS + EXTRA_PATH_DOCS:
        for line in Path(file).read_text().splitlines():
            refs.update(x[1:-1] for x in matches(pat, line))
            links = [x[2:-1] for x in matches(r'\]\([A-Za-z0-9_./#-]+\)', line)]
            links += [x.split(':', 1)[1].strip() for x in
                      matches(r'^\[[A-Za-z0-9_.-]+\]: +[A-Za-z0-9_./#-]+', line)]
            refs.update(link_target(file, x.split('#', 1)[0]) for x in links if x)
    refs = {x.removeprefix('./') for x in refs} & tracked
    files = content | refs
    previous = signal.getsignal(signal.SIGTERM)
    signal.signal(signal.SIGTERM, lambda *_: sys.exit(143))
    try:
        with tempfile.TemporaryDirectory(prefix='es-docs-claims-') as scratch:
            tree = Path(scratch) / 'tree'
            tree.mkdir()
            for file in sorted(files):
                dst = tree / file
                dst.parent.mkdir(parents=True, exist_ok=True)
                if file in content:
                    shutil.copy2(root / file, dst)
                else:
                    dst.touch()
            shutil.copy2(root / 'src/eigenscript', tree / 'src/eigenscript')
            subprocess.run(['git', '-c', 'safe.directory=*', 'init', '-q', str(tree)], check=True)
            subprocess.run(['git', '-C', str(tree), '-c', 'safe.directory=*',
                            'update-index', '--index-info'], input=index, text=True, check=True)
            def gate():
                return subprocess.run(['bash', 'tools/docs_claims_check.sh'], cwd=tree,
                                      text=True, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT, timeout=90)
            passed = 0
            with (tree / 'docs/reference/SPEC.md').open('a') as spec:
                spec.write('\n[Project README](../../README.md) in the [repository root](../../).\n')
            result = gate()
            ok = result.returncode == 0
            passed += ok
            print(f'SELFTEST: control: {"PASS" if ok else "FAIL"}')
            if not ok:
                print('\n'.join(x for x in result.stdout.splitlines() if x.startswith(('RED:', 'docs-claims:'))))
            page = tree / 'docs/design/_posts/2026-12-11-liquid-2782.md'
            page.parent.mkdir(parents=True, exist_ok=True)
            page.write_text('Example <!-- {% raw %} -->`{{x}}`<!-- {% endraw %} -->.\n'
                            '`{{x}}`\n{% include_relative README.md %}\n')
            result = gate()
            seen = [line for line in result.stdout.splitlines() if line.startswith('RED:')]
            ok = result.returncode == 1 and seen == [
                "RED: docs/design/_posts/2026-12-11-liquid-2782.md:2: unprotected Liquid '{{' (#2782)",
                "RED: docs/design/_posts/2026-12-11-liquid-2782.md:3: unprotected Liquid '{% include_relative README.md %}' (#2782)",
                "RED: docs/design/_posts/2026-12-11-liquid-2782.md: missing from docs/README.md",
            ]
            passed += ok
            print(f'SELFTEST: pages-liquid: {"PASS" if ok else "FAIL"}')
            if not ok:
                print('\n'.join(seen))
            page.unlink()
            # #3202: a release review record needs no index line;
            # any other unlinked page, or a record name elsewhere, stays RED.
            for label, rel, witness in [
                ('release-record-unlinked', 'docs/release-reviews/v9.9.9.md', None),
                ('release-reviews-other-page', 'docs/release-reviews/notes.md',
                 'RED: docs/release-reviews/notes.md: missing from docs/README.md'),
                ('release-record-suffix', 'docs/release-reviews/v9.9.9-draft.md',
                 'RED: docs/release-reviews/v9.9.9-draft.md: missing from docs/README.md'),
                ('release-record-elsewhere', 'docs/design/v9.9.9.md',
                 'RED: docs/design/v9.9.9.md: missing from docs/README.md'),
                # A record name as a prefix or inside a deeper path, and the
                # wrong number of version parts: the match is the whole path.
                ('release-record-prefix', 'docs/release-reviews/v9.9.9.md.md',
                 'RED: docs/release-reviews/v9.9.9.md.md: missing from docs/README.md'),
                ('release-record-nested', 'docs/guide/release-reviews/v9.9.9.md',
                 'RED: docs/guide/release-reviews/v9.9.9.md: missing from docs/README.md'),
                ('release-record-two-parts', 'docs/release-reviews/v9.9.md',
                 'RED: docs/release-reviews/v9.9.md: missing from docs/README.md'),
                ('release-record-four-parts', 'docs/release-reviews/v9.9.9.9.md',
                 'RED: docs/release-reviews/v9.9.9.9.md: missing from docs/README.md'),
            ]:
                page = tree / rel
                made = not page.parent.exists()
                page.parent.mkdir(parents=True, exist_ok=True)
                page.write_text('Range: v9.9.8..' + '0' * 40 + '\nVerdict: clean\n')
                result = gate()
                seen = [line for line in result.stdout.splitlines() if line.startswith('RED:')]
                ok = (result.returncode == 0 and not seen) if witness is None else (
                    result.returncode == 1 and seen == [witness])
                passed += ok
                print(f'SELFTEST: {label}: {"PASS" if ok else "FAIL"}')
                if not ok:
                    print('\n'.join(seen))
                page.unlink()
                if made:
                    page.parent.rmdir()
            def removed_case(name, file, plant, should_red):
                nonlocal passed
                p = tree / file
                original = p.read_text()
                p.write_text(original + '\n' + plant + '\n')
                result = gate()
                red_for_file = (f'RED: {file}:' in result.stdout and
                                'removed text reappeared:' in result.stdout)
                ok = ((result.returncode != 0 and red_for_file) if should_red
                      else result.returncode == 0)
                passed += ok
                print(f'SELFTEST: removed-text-{name}: {"PASS" if ok else "FAIL"}')
                if not ok:
                    print('\n'.join(x for x in result.stdout.splitlines()
                                    if x.startswith(('RED:', 'docs-claims:'))))
                p.write_text(original)

            short = REMOVED_STRICT_SENTENCES[3][1]
            words = short.split()
            removed_case('found-rewrapped', 'README.md',
                         ' '.join(words[:5]) + '\n' + ' '.join(words[5:]), True)
            removed_case('found-another-read-file', 'docs/internals/CI.md', short, True)
            removed_case('found-list-item', 'README.md', '- ' + short, True)
            removed_case('found-quoted-lines', 'README.md',
                         '\n'.join('> ' + line for line in short.splitlines()), True)
            removed_case('found-blank-line', 'README.md',
                         ' '.join(words[:6]) + '\n\n' + ' '.join(words[6:]), True)
            removed_case('found-double-quote-one-line', 'README.md',
                         '> > ' + ' '.join(words), True)

            removed_case('not-found-part', 'README.md', ' '.join(words[:-2]), False)
            removed_case('not-found-reworded', 'README.md', short.replace('off', 'disabled'), False)
            removed_case('not-found-double-quote-lines', 'README.md',
                         '\n'.join('> > ' + line for line in short.splitlines()), False)
            removed_case('not-found-list-quote-lines', 'README.md',
                         '\n'.join('- > ' + line for line in short.splitlines()), False)
            box = REMOVED_STRICT_SENTENCES[5][1]
            box_words = box.replace('> ', '').split()
            # A quote sign stuck to the next word, over the box's own lines and on one line.
            removed_case('not-found-tight-quote-lines-and-single', 'README.md',
                         '\n'.join('>' + line[2:] for line in box.splitlines()) +
                         '\n>' + ' '.join(box_words), False)
            box_lines = box.splitlines()
            removed_case('not-found-box-bare-quote', 'README.md',
                         '\n'.join(box_lines[:3] + ['>'] + box_lines[3:]), False)

            removed_case('scope-read-file', 'docs/internals/CI.md', short, True)
            removed_case('scope-unread-changelog', 'CHANGELOG.md', short, False)
            for label, file, plant, witness in [
                ('path', 'README.md', '\n`docs/NO_SUCH_1275.md`\n', 'references'),
                ('spec-link', 'docs/reference/SPEC.md', '\n[Outside the repo](../../../README.md)\n',
                 'references ../README.md, absent from git and make'),
                ('comparison-link', 'docs/guide/COMPARISON.md', '\n[Missing](NO_SUCH_2701.md)\n',
                 'references docs/guide/NO_SUCH_2701.md, absent from git and make'),
                ('flag', 'docs/llms.txt', '\n`eigenscript --no-such-1275`\n', '--no-such-1275'),
                ('target', 'CLAUDE.md', '\n`make no-such-1275`\n', 'make no-such-1275'),
                ('name', 'README.md', '\n`no_such_1275 of null`\n', 'no_such_1275'),
                ('contract-name', 'docs/reference/PREDICATES.md',
                 '\n`no_such_contract_1944 of\n', 'no_such_contract_1944'),
                ('count', 'docs/internals/ARCHITECTURE.md', '\nThe 77\n`lib/` modules and a 47-widget toolkit.\n',
                 'hand-typed count "77 `lib/` modules"'),
                ('stale-concurrency', 'docs/reference/BUILTINS.md',
                 '\n## Concurrency\nScheduling lands in a later increment.\n## End selftest\n',
                 'describes shipped task scheduling as a later increment'),
            ]:
                p = tree / file
                original = p.read_text()
                if label == 'stale-concurrency':
                    p.write_text(original.replace('## Concurrency\n',
                                                  '## Concurrency\n' + plant, 1))
                else:
                    p.write_text(original + plant)
                result = gate()
                ok = result.returncode != 0 and witness in result.stdout
                passed += ok
                print(f'SELFTEST: {label}: {"PASS" if ok else "FAIL"}')
                p.write_text(original)
            p = tree / 'docs/reference/BUILTINS.md'
            original = p.read_text()
            p.write_text(original + '\nA diagnostic option can make those libraries write messages.\n')
            result = gate()
            ok = result.returncode == 0
            passed += ok
            print(f'SELFTEST: target-prose: {"PASS" if ok else "FAIL"}')
            p.write_text(original)
            p = tree / 'docs/reference/BUILTINS.md'
            original = p.read_text()
            # Keep the plant live when the generated description changes (#3450).
            planted, rows = re.subn(r'^(\|[ \t]*`gfx_open`[ \t]*\|.*)\|[ \t]*$',
                                    r'\1 Returns 1 on success. |', original, flags=re.M)
            if rows != 1:
                raise ValueError(f'bool-result: expected one gfx_open table row, found {rows}')
            p.write_text(planted)
            result = gate()
            ok = result.returncode == 1 and 'bool builtin gfx_open has numeric result claim' in result.stdout
            passed += ok
            print(f'SELFTEST: bool-result: {"PASS" if ok else "FAIL"}')
            p.write_text(original)
            # Exercise prose beyond the argument paragraph even when a font
            # note is renamed or removed. Only the section heading is required.
            gfx = re.search(r'^## Graphics \(SDL2\) Extension\n.*?(?=^## |\Z)', original, re.M | re.S)
            assert gfx, 'strict-later-gfx: missing graphics section'
            for label, anchor, replacement, witness in [
                ('strict-intro', '**Wrong-typed and wrong-arity arguments (#1007).**',
                 '**Wrong-typed and wrong-arity arguments (#1007).** Invalid input answers quietly by default.', 'describes argument guards as quiet by default'),
                ('strict-later-gfx', gfx[0], gfx[0] + '\nInvalid input answers quietly by default.\n\n',
                 'describes argument guards as quiet by default'),
                ('strict-audio', '## Audio (additional)',
                 '## Audio (additional)\nInvalid input answers quietly by default.', 'describes argument guards as quiet by default'),
                ('strict-core-row', '## Core Language',
                 '## Core Language\nStrict mode is off by default for bad arguments.', 'describes argument guards as quiet by default'),
                # Anchor the false claim to the table row, independent of its prose.
                ('strict-audio-row', '| `audio_stream_push` | `audio_stream_push of samples` |',
                 '| `audio_stream_push` | `audio_stream_push of samples` | Invalid input answers quietly by default.',
                 'describes argument guards as quiet by default'),
                ('strict-section-missing', '## Audio (additional)',
                 '## Removed audio heading', "strict-opt-in section 'Audio (additional)' must exist exactly once"),
                ('strict-gfx-section-missing', '## Graphics (SDL2) Extension',
                 '## Removed graphics heading', "strict-opt-in section 'Graphics (SDL2) Extension' must exist exactly once"),
            ]:
                assert original.count(anchor) == 1, (label, anchor)
                p.write_text(original.replace(anchor, replacement, 1))
                result = gate()
                ok = result.returncode != 0 and witness in result.stdout
                passed += ok
                print(f'SELFTEST: {label}: {"PASS" if ok else "FAIL"}')
                p.write_text(original)
            p.write_text(original + '\n`EIGS_STRICT=1` opts into catchable errors for non-finite arithmetic and invalid argument types; by default IEEE values remain.\n')
            result = gate()
            ok = result.returncode != 0 and 'opts into invalid-argument errors' in result.stdout
            passed += ok
            print(f'SELFTEST: stale-strict-opt-in: {"PASS" if ok else "FAIL"}')
            if not ok:
                print(result.stdout)
            p.write_text(original)
            p.write_text(original + '\nAn explicit `EIGS_STRICT=1` setting opts into strict mode.\n')
            result = gate()
            ok = result.returncode == 0
            passed += ok
            print(f'SELFTEST: strict-explicit-setting: {"PASS" if ok else "FAIL"}')
            if not ok:
                print(result.stdout)
            p.write_text(original)
            p.write_text(original + '\nA wrong-type argument raises under `EIGS_STRICT=1`.\n')
            result = gate()
            ok = result.returncode != 0 and 'makes an argument guard conditional' in result.stdout
            passed += ok
            print(f'SELFTEST: stale-guard-state: {"PASS" if ok else "FAIL"}')
            if not ok:
                print(result.stdout)
            p.write_text(original)
            arithmetic = ('\n## Self-test boundary\n| Mode | Result |\n|---|---|\n| wrong-type argument | accepted by default |\n'
                          'Scalar arithmetic and its existing list forms accept infinity and NaN: with\n'
                          '`EIGS_STRICT` unset or `0`, the result follows IEEE 754 and C libm; with '
                          '`EIGS_STRICT=1`, a non-finite result raises through the existing arithmetic or\n'
                          'domain trap, while a finite result answers.\n')
            p.write_text(original + arithmetic)
            result = gate(); ok = result.returncode == 0; passed += ok
            print(f'SELFTEST: stale-guard-block-boundary: {"PASS" if ok else "FAIL"}')
            # No full stop ends the guard wording, so only the heading boundary keeps it out of
            # the sentence below the heading.
            heading = ('\nWrong-type argument handling\n### Arithmetic result\n'
                       'With `EIGS_STRICT=1`, a non-finite result raises.\n')
            p.write_text(original + heading)
            result = gate(); ok = result.returncode == 0; passed += ok
            print(f'SELFTEST: stale-guard-heading-boundary: {"PASS" if ok else "FAIL"}')
            p.write_text(original + '\n| Wrong type | raises under `EIGS_STRICT=1` |\n')
            result = gate()
            ok = result.returncode != 0 and 'makes an argument guard conditional' in result.stdout
            passed += ok
            print(f'SELFTEST: stale-guard-table-cell: {"PASS" if ok else "FAIL"}')
            p.write_text(original)
            script = tree / 'tools/docs_claims_check.sh'
            script_text = script.read_text()
            planted = script_text.replace("files = ('README.md', *[str(p) for p in sorted(Path('docs').rglob('*.md'))],\n             'docs/llms.txt')\n\n    def words_and_lines", "files = ()\n\n    def words_and_lines", 1)
            assert planted != script_text
            script.write_text(planted); result = gate(); script.write_text(script_text)
            ok = result.returncode != 0 and 'REMOVED TEXTS examined 0 text(s)' in result.stdout
            passed += ok
            print(f'SELFTEST: removed-text-empty-files: {"PASS" if ok else "FAIL"}')
            p = tree / 'tests/test_doc_examples.py'
            original = p.read_text()
            p.write_text(original.replace('"README.md":', '# "README.md":', 1))
            result = gate()
            ok = result.returncode != 0 and 'README.md has no POPULATION row' in result.stdout
            passed += ok
            print(f'SELFTEST: enrolment: {"PASS" if ok else "FAIL"}')
            p.write_text(original)
            p = tree / 'docs/reference/PREDICATES.md'
            original = p.read_text()
            p.write_text(original.replace('```eigenscript', '```text'))
            p = tree / 'tests/test_doc_examples.py'
            table_text = p.read_text()
            p.write_text(table_text.replace('"docs/reference/PREDICATES.md":', '# "docs/reference/PREDICATES.md":', 1))
            result = gate()
            ok = result.returncode != 0 and 'docs/reference/PREDICATES.md has no' in result.stdout
            passed += ok
            print(f'SELFTEST: declared-set: {"PASS" if ok else "FAIL"}')
            print('\n'.join(x for x in result.stdout.splitlines()
                            if x.startswith('RED: docs/reference/PREDICATES.md')))
            print(f'SELFTEST: 51 case(s) run, {passed} passed, {51-passed} failed')
            return 0 if passed == 51 else 1
    finally:
        signal.signal(signal.SIGTERM, previous)


def main():
    if sys.argv[1:] == ['--selftest']:
        return selftest()
    docs = os.environ.get('DOCS_CLAIMS_DOCS', '').split() or DOCS
    for file in docs:
        if not Path(file).is_file():
            red(f'document {file} does not exist')
    binary = next((p for p in ('src/eigenscript', 'build/release/eigenscript')
                   if Path(p).is_file() and os.access(p, os.X_OK)), None)
    if not binary:
        red('no eigenscript binary; build with make')
        return 1
    tracked, products = source_and_products()
    paths(dict.fromkeys(docs + EXTRA_PATH_DOCS), tracked, products)
    flags(docs, run(binary, '--help'))
    targets(docs)
    api = run(binary, '--api')
    known = name_vocabulary(api)
    names(docs, known)
    names(('docs/reference/SPEC.md', 'docs/reference/PREDICATES.md', 'docs/explanation/OBSERVER.md'), known,
          record_population=False)
    source_call_claims(known)
    builtin_families(docs, api)
    stale_concurrency_claims()
    enrolment()
    stdlib_headings()
    changelog_version()
    pages_liquid()
    root = Path("docs")
    front = {"README.md", "index.md", "llms.txt", "_config.yml"}
    for path in root.iterdir():
        if path.is_file() and path.name not in front:
            red(f"{path}: place new documentation in an audience directory")
    links = set(re.findall(r"\]\(([^)#]+)", (root / "README.md").read_text()))
    for path in root.rglob("*.md"):
        relative = path.relative_to(root).as_posix()
        # #3202: a release review record is committed in its own cut PR, which
        # may change nothing else (tools/release_review_guard.sh), so the index
        # links release-reviews/README.md, which points to the records.
        if RELEASE_RECORD.fullmatch(relative):
            continue
        if relative not in front and relative not in links:
            red(f"{path}: missing from docs/README.md")
    for doc in pages_sources():
        if doc.suffix == '.md' and doc != Path('docs/reference/SPEC.md'):
            if '**Promise:**' in doc.read_text(encoding='utf-8'):
                red(f'{doc}: language promises belong in docs/reference/SPEC.md')
    derived_counts()
    strict_opt_in_wording()
    stale_guard_state_wording()
    removed_strict_sentences()
    bool_result_wording()
    check_floors()
    for kind in ('PATHS', 'FLAGS', 'TARGETS', 'NAMES', 'DOC ENROLMENT'):
        if counts[kind] == 0:
            red(f'{kind} examined 0')
    if not errors:
        print('docs-claims: OK — PATHS {PATHS}, FLAGS {FLAGS}, MAKE TARGETS {TARGETS}, '
              'NAMES {NAMES}, DOC ENROLMENT {DOC ENROLMENT}'.format(**counts))
    else:
        print(f'docs-claims: FAILED ({len(errors)} reference error(s))')
    return int(bool(errors))


try:
    sys.exit(main())
except Exception as exc:
    print(f'docs-claims: ABORTED: {type(exc).__name__}: {exc}', file=sys.stderr)
    sys.exit(1)
PY
