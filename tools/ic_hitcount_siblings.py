#!/usr/bin/env python3
"""Derive IC counter siblings from C function boundaries and direct calls."""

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
                result[(path, name)] = source[start:pos + 1]
                name = None
    return result


funcs = {}
for source in ("src/vm.c", "src/jit.c"):
    funcs.update(functions(source))

known = {name for _, name in funcs}
counters = {}
calls = {}
for key, body in funcs.items():
    ids = {int(x) for x in re.findall(r"EIGS_IC_HIT(?:_IF_LAST)?\(0*([0-9]+)\)", body)}
    ids.update(int(x) for x in re.findall(r"EIGS_IC_0*([0-9]+)", body))
    counters[key] = ids
    calls[key] = {name for name in re.findall(r"\b([A-Za-z_]\w*)\s*\(", body)
                  if name in known}

owners = {n: {key for key, ids in counters.items() if n in ids} for n in range(1, 31)}
for n in range(1, 31):
    siblings = set()
    for owner in owners[n]:
        siblings.update(counters[owner])
        for called in calls[owner]:
            for key, ids in counters.items():
                if key[1] == called:
                    siblings.update(ids)
    siblings.discard(n)
    print(f"IC-{n:02d}\t" + " ".join(f"IC-{x:02d}" for x in sorted(siblings)))

if not all(owners.values()):
    missing = [f"IC-{n:02d}" for n, found in owners.items() if not found]
    print("no source owner for " + ", ".join(missing), file=sys.stderr)
