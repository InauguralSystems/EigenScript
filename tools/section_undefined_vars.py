#!/usr/bin/env python3
"""Refuse undefined uppercase variables in every suite section (#2544).

Order and scope are not modelled: a setter anywhere in the fragment, its source
closure, or the runner's source closure counts as set everywhere in that fragment.
Bare names inside `$(( ))` and `(( ))` are reads. Shell features absent from the real suite population are not interpreted: constructs that can implicitly set variables, expanded here-documents, and source options are refused with TokenizerGap.
Reads are literal $NAME and ${NAME...} expansions in the reached suite syntax; safe default/alternate operands do not make the guarded name a required input.
Shell syntax belongs to _shell_tokens; this consumer uses token roles and APIs.
The documented environment contract is ONLY tests/README.md's marked table.
"""
from __future__ import annotations

import argparse
import functools
import pathlib
import re
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

from _shell_tokens import (TokenizerGap, assignment_split, emptied, simple_commands,
                           tokenize_file, unquote)

UPPER = re.compile(r'(?=[A-Z_0-9]*[A-Z])[A-Z_][A-Z_0-9]*\Z')
IDENT = re.compile(r'[a-zA-Z_][a-zA-Z_0-9]*\Z')
ENV_START = '<!-- suite-environment -->'
ENV_END = '<!-- /suite-environment -->'


_REF = re.compile(r"(?<!\\)\$(?:\{([A-Za-z_][A-Za-z_0-9]*)|([A-Za-z_][A-Za-z_0-9]*))")
_ARITH = re.compile(r'(?<![$#])\b([A-Za-z_][A-Za-z_0-9]*)\b')
_SETTERS = frozenset({'read', 'readarray', 'mapfile', 'printf', 'getopts', 'wait',
                      'declare', 'typeset', 'local', 'export', 'readonly', 'unset'})
_REFUSED = frozenset({'select', 'coproc', 'let'})


def arithmetic_spans(text):
    """(start, end) of the body of each $(( ... )) in a word, by paren depth.
    An unbalanced one is refused: a read inside it would otherwise be lost."""
    spans, i = [], text.find('$((')
    while i >= 0:
        depth, j = 2, i + 3
        while j < len(text) and depth:
            depth += {'(': 1, ')': -1}.get(text[j], 0)
            j += 1
        if depth:
            raise TokenizerGap(f'unbalanced $(( in {text!r}')
        spans.append((i + 3, j - 2))
        i = text.find('$((', j)
    return spans


def _arith_reads(text, offset=0):
    return [(m.group(1), offset + m.start()) for m in _ARITH.finditer(text)
            if not text[:m.start()].rstrip().endswith(('$', '${'))]


def word_effects(text, arithmetic=False):
    """The expansion subset used by the real suite tree; refuse elsewhere."""
    reads = [(m.group(1) or m.group(2), m.start()) for m in _REF.finditer(text)
             if not (m.group(1) and text[m.end():].startswith((':-', ':=', ':+', '-', '=', '+')))]
    if arithmetic:
        reads.extend(_arith_reads(text))
    else:
        # Bare names inside $(( ... )) are reads (#2544: `TOTAL=$((TOTL + 1))`).
        for start, end in arithmetic_spans(text):
            reads.extend(_arith_reads(text[start:end], start))
    return reads


def command_reading(command):
    words = [unquote(t.text) for t in command if t.role in ('command', 'argument')]
    while words and (assignment_split(words[0]) or words[0] in ('command', 'builtin', 'env', 'sudo', 'nohup')):
        words.pop(0)
    return words


def command_setters(command, path):
    words = command_reading(command)
    if not words:
        return set()
    name, args = words[0], words[1:]
    if name in _REFUSED:
        raise TokenizerGap(f'{path}:{command[0].line}: refused unsupported {name} construct')
    if name not in _SETTERS:
        return set()
    if name == 'read' and not any(not a.startswith('-') for a in args):
        raise TokenizerGap(f'{path}:{command[0].line}: refused unsupported implicit read/REPLY setter')
    if name in ('mapfile', 'readarray') and not any(not a.startswith('-') for a in args):
        raise TokenizerGap(f'{path}:{command[0].line}: refused unsupported implicit {name}/MAPFILE setter')
    if name == 'getopts':
        raise TokenizerGap(f'{path}:{command[0].line}: refused unsupported getopts/OPTARG setter')
    out = set()
    for i, arg in enumerate(args):
        candidate = ''
        if name == 'printf' and arg == '-v' and i + 1 < len(args): candidate = args[i + 1]
        elif name == 'wait' and arg == '-p' and i + 1 < len(args): candidate = args[i + 1]
        elif name == 'read' and not arg.startswith('-'): candidate = arg
        elif name in ('declare', 'typeset', 'local', 'export', 'readonly') and not arg.startswith('-'):
            candidate = arg.split('=', 1)[0]
        if IDENT.fullmatch(candidate): out.add(candidate)
    return out


@functools.lru_cache(maxsize=1)
def bash_variables():
    # After one command, as in any fragment: PIPESTATUS exists only once a
    # command has run.  Variables bash sets in a context (REPLY, MAPFILE,
    # OPTARG, BASH_REMATCH, COPROC) come from implicit_setters() instead.
    result = subprocess.run(['env', '-i', 'bash', '--norc', '--noprofile', '-c', ':; compgen -v'],
                            text=True, capture_output=True, timeout=10, check=True)
    return set(result.stdout.splitlines())


def documented_environment(root):
    doc = root / 'tests/README.md'
    if not doc.exists():
        raise ValueError(f'{doc}: missing required {ENV_START} and {ENV_END} markers')
    text = doc.read_text()
    if ENV_START not in text or ENV_END not in text:
        raise ValueError(f'{doc}: missing required {ENV_START} and {ENV_END} markers')
    table = text.split(ENV_START, 1)[1].split(ENV_END, 1)[0]
    return {m.group(1) for m in re.finditer(r'^\| `([A-Z_][A-Z_0-9]*)` \|', table, re.M)}



class Reader:
    def __init__(self, root):
        self.root = root.resolve()
        self.cache, self.nodes, self.edges = {}, {}, {}
        self.file_cache, self.data_cache, self.resolved = {}, {}, {}

    def resolve(self, path):
        if path not in self.resolved:
            canonical = path.resolve()
            self.resolved[path] = self.resolved[canonical] = canonical
        return self.resolved[path]

    def source_path(self, word):
        expansions = []
        literal = unquote(word, expansions)
        if not expansions:
            path = pathlib.Path(literal)
            if path.is_absolute():
                return path
            candidate = self.root / 'src' / path
            return candidate if candidate.is_file() else None
        if len(expansions) == 1 and str(expansions[0]) in ('$TESTS_DIR', '${TESTS_DIR}'):
            return pathlib.Path(unquote(word).replace(str(expansions[0]), str(self.root / 'tests'), 1))
        return None

    def read(self, path):
        path = self.resolve(path)
        if path in self.cache:
            return
        self.nodes[path], self.edges[path] = [], []

        def walk(body, base=0, guards=frozenset()):
            tokens = tokenize_file(body, str(path))
            self.nodes[path].append((tokens, body, base, guards))
            for tok in tokens:
                for sub in tok.subst:
                    start = body.find(sub, tok.start)
                    line = getattr(sub, 'source_line', None)
                    delta = line - 1 if line is not None else body[:start].count('\n') if start >= 0 else tok.line - 1
                    guard = getattr(sub, 'array_guard', None)
                    walk(sub, base + delta, guards | ({guard} if guard else set()))
            for command in simple_commands(tokens):
                raw = [t for t in command if t.role in ('command', 'argument')]
                words = command_reading(command)
                for words in ([words] if words else []):
                    if words[0] not in ('.', 'source'):
                        continue
                    i = next((i for i, t in enumerate(raw) if words[0] in (unquote(t.text), emptied(t.text))), None)
                    if i is not None:
                        i += 1
                        if i < len(raw) and unquote(raw[i].text) == '--':
                            raise TokenizerGap(f'{path}:{raw[i].line}: refused unsupported source -- option')
                        source = self.source_path(raw[i].text) if i < len(raw) else None
                        if source is None:
                            continue
                        if source.is_file():
                            self.edges[path].append((guards, self.resolve(source)))
        walk(path.read_text())
        self.cache[path] = True

    def files(self, path, seen=None, associations=frozenset()):
        path = self.resolve(path)
        key = path, frozenset(associations)
        if seen is None:
            if key not in self.file_cache:
                self.file_cache[key] = frozenset(self.files(path, set(), set(associations)))
            return set(self.file_cache[key])
        if path in seen or not path.is_file():
            return seen
        seen.add(path); self.read(path)
        # Unconditional source helpers supply array types before guarded code.
        for guarded in (False, True):
            sources = {p for guard, p in self.edges[path] if bool(guard) == guarded}
            for source in sources:
                self.files(source, seen, associations)
        return seen

    def data(self, path, associations):
        path = self.resolve(path)
        if path in self.data_cache:
            return self.data_cache[path]
        definitions, reads = set(), []
        for tokens, body, base, guards in self.nodes[path]:
            if guards:
                continue
            previous = None
            for tok in tokens:
                if tok.role == 'name' and previous and previous.text in ('for', 'select'):
                    definitions.add(unquote(tok.text))
                if tok.kind == 'word' and tok.text == '=~' and tok.role == 'test':
                    definitions.add('BASH_REMATCH')
                if tok.role == 'reserved' and tok.text in ('select', 'coproc'):
                    raise TokenizerGap(f'{path}:{tok.line}: refused unsupported {tok.text} construct')
                if tok.kind in ('word', 'pattern', 'arith') and tok.role != 'delimiter':
                    expr = str(tok.text[2:-2]) if tok.kind == 'arith' else tok.text
                    for name, pos in word_effects(expr, tok.kind == 'arith'):
                        if UPPER.fullmatch(name):
                            reads.append((base + tok.line + expr[:pos].count('\n'), name))
                if tok.heredoc is not None:
                    target = next((t for t in tokens if t.role == 'delimiter' and t.start > tok.start), None)
                    if target is not None and unquote(target.text) == target.text:
                        raise TokenizerGap(f'{path}:{tok.line}: refused unsupported expanded heredoc')
                previous = tok
            for command in simple_commands(tokens):
                definitions.update(pair[0] for t in command if t.role == 'assignment' and (pair := assignment_split(t.text)))
                definitions.update(command_setters(command, path))
        self.data_cache[path] = definitions, reads
        return definitions, reads


def scan(root: pathlib.Path, fragments: list[pathlib.Path]) -> list[tuple[str, int, str]]:
    reader = Reader(root)
    shared = bash_variables() | documented_environment(root)
    builtin_a = set()
    runner = root / 'tests/run_all_tests.sh'
    common = reader.files(runner, associations=builtin_a)
    common_a = set()
    findings = []
    examined = read_count = 0
    for fragment in fragments:
        path = reader.resolve(fragment if fragment.is_absolute() else root / fragment)
        files = common | reader.files(path, associations=common_a)
        associations = set()
        files = reader.files(runner, associations=associations) | reader.files(path, associations=associations)
        defined, reads = set(shared), []
        for file in files:
            extra_sets, extra_reads = reader.data(file, associations)
            defined.update(extra_sets)
            if file == path:
                reads.extend(extra_reads)
        read_count += len(reads)
        findings.extend((str(fragment), line, name) for line, name in reads if name not in defined)
        examined += 1
    if not examined == len(fragments) > 0:
        raise ValueError(f'examined {examined} of {len(fragments)} fragments (empty population)')
    scan.examined, scan.read_count = examined, read_count
    return sorted(set(findings))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--selftest', action='store_true')
    parser.add_argument('--root', type=pathlib.Path, default=pathlib.Path(__file__).resolve().parents[1])
    args = parser.parse_args()
    if args.selftest:
        from section_undefined_vars_test import selftest
        return selftest()
    root = args.root.resolve()
    population = sorted((root / 'tests/sections').glob('*.sh'))
    try:
        findings = scan(root, population)
        assert scan.examined == len(population) > 0
    except (TokenizerGap, ValueError, OSError, subprocess.SubprocessError) as exc:
        print(f'section-undefined-vars: ERROR: {exc}', file=sys.stderr)
        return 2
    for path, line, name in findings:
        print(f'FAIL: {path}:{line}: undefined variable {name}')
    print(f'section-undefined-vars: examined {scan.examined} fragments, {scan.read_count} reads, {len(findings)} undefined')
    return int(bool(findings))


if __name__ == '__main__':
    sys.exit(main())
