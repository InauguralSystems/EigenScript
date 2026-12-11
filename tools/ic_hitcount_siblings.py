#!/usr/bin/env python3
"""Derive IC counter siblings from C function boundaries and calls through inline wrappers."""

import re
import sys
from pathlib import Path


def functions(path: str):
    source = Path(path).read_text()
    # Preserve offsets while removing tokens whose braces are not C syntax.
    clean = re.sub(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\])*\"|'(?:\\.|[^'\\])*'",
                   lambda m: "".join("\n" if c == "\n" else " " for c in m.group()),
                   source, flags=re.S)
    result = {}
    depth = 0
    start = 0
    name = None
    for pos, char in enumerate(clean):
        if char == "{" and depth == 0:
            prefix = clean[max(clean.rfind(";", 0, pos), clean.rfind("}", 0, pos)) + 1:pos]
            match = re.search(r"\b([A-Za-z_]\w*)\s*\((?:[^(){}]|\([^(){}]*\))*\)\s*$", prefix)
            if match:
                name, start = match.group(1), pos
            depth = 1
        elif char == "{" and depth:
            depth += 1
        elif char == "}" and depth:
            depth -= 1
            if depth == 0 and name:
                result[(path, name)] = (source[start:pos + 1], bool(re.search(r"\binline\b", prefix)))
                name = None
    return result


funcs = {}
for source in ("src/vm.c", "src/vm_internal.h", "src/vm_jit.c", "src/jit.c"):
    funcs.update(functions(source))

known = {name for _, name in funcs}
counters = {}
calls = {}
for key, (body, _) in funcs.items():
    ids = {int(x) for x in re.findall(r"EIGS_IC_HIT(?:_IF_LAST)?\(0*([0-9]+)\)", body)}
    ids.update(int(x) for x in re.findall(r"EIGS_IC_0*([0-9]+)", body))
    counters[key] = ids
    calls[key] = {name for name in re.findall(r"\b([A-Za-z_]\w*)\s*\(", body)
                  if name in known}

# A call to an inline property wrapper still reaches its underlying cache
# primitive. Follow inline wrappers until the first counter-bearing body.
by_name = {}
for key in funcs:
    by_name.setdefault(key[1], []).append(key)


def called_counters(owner):
    ids = set()
    pending = list(calls[owner])
    visited = set()
    while pending:
        name = pending.pop()
        if name in visited:
            continue
        visited.add(name)
        for key in by_name[name]:
            if counters[key]:
                ids.update(counters[key])
            elif funcs[key][1]:
                pending.extend(calls[key])
    return ids


owners = {n: {key for key, ids in counters.items() if n in ids} for n in range(1, 31)}
for n in range(1, 31):
    siblings = set()
    for owner in owners[n]:
        siblings.update(counters[owner])
        siblings.update(called_counters(owner))
    siblings.discard(n)
    print(f"IC-{n:02d}\t" + " ".join(f"IC-{x:02d}" for x in sorted(siblings)))

if not all(owners.values()):
    missing = [f"IC-{n:02d}" for n, found in owners.items() if not found]
    print("no source owner for " + ", ".join(missing), file=sys.stderr)
