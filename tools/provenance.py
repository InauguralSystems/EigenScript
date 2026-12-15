"""Inventory old C lines at a single committed revision. See docs/internals/PROVENANCE.md."""
import argparse
from collections import defaultdict
from itertools import groupby
from pathlib import Path
import re
import subprocess
import sys

from tree_sitter import Language, Parser
import tree_sitter_c

ROOT = Path(__file__).resolve().parents[1]
CUTOFF = 1782950400  # 2026-07-02 00:00 UTC
PARSER = Parser(Language(tree_sitter_c.language()))
CLAIM = re.compile(rb"\b(safe\s+because|always|never|cannot)\b", re.I)
OWN = re.compile(rb"\b\w*(?:incref|decref|freelist|refcount|_retain|_release)\w*\b"
                 rb"|\b(?:free|x?(?:malloc|calloc|realloc|strdup)|eigs_strdup)\s*\(")
# Consume literals first so comment delimiters inside them stay literal.
C_TOKEN = re.compile(rb'''"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|//[^\n]*|/\*.*?\*/''', re.S)
OUTPUT = re.compile(rb"\b(?:puts|printf|fprintf|assert|strcmp|memcmp)\s*\(")


def git(*args):
    return subprocess.check_output(["git", "--no-replace-objects", *args], cwd=ROOT)


def old_lines(rev, path):
    old = False
    index = 0
    for record in git("blame", "--line-porcelain", rev, "--", path).split(b"\n"):
        if record.startswith(b"author-time "):
            old = int(record.split()[1]) < CUTOFF
        elif record.startswith(b"\t"):
            index += 1
            if old:
                yield index


def regions(source):
    """Keep file scope explicit, including declarations and macro definitions."""
    functions = {}
    comments = {}

    # Collect comments before removing directives. A block can start in a
    # macro and continue onto a physical line outside the directive.
    line = 1
    offset = 0

    def mask_comment(match):
        nonlocal line, offset
        token = match[0]
        line += source.count(b"\n", offset, match.start())
        offset = match.start()
        if not token.startswith(b"/"):
            return token
        for i, part in enumerate(token.split(b"\n"), line):
            comments[i] = b" ".join(filter(None, (comments.get(i), part)))
        return re.sub(rb"[^\n]", b" ", token)

    source = C_TOKEN.sub(mask_comment, source)
    # Macro bodies can look like incomplete function bodies to a C parser.
    # Retain every physical newline so ranges still index the original blob.
    source = re.sub(rb"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*",
                    lambda m: b"\n" * m[0].count(b"\n"), source, flags=re.M)
    tree = PARSER.parse(source)
    pending = [tree.root_node]
    while pending:
        node = pending.pop()
        start, end = node.start_point.row + 1, node.end_point.row + 1
        if node.type == "function_definition":
            name = node.child_by_field_name("declarator")
            while name and name.type != "identifier":
                name = name.child_by_field_name("declarator")
            if name:
                label = f"{name.text.decode()}@{start}"
                for i in range(start, end + 1):
                    functions[i] = label
        pending.extend(reversed(node.named_children))
    return functions, comments


def ranks(path, code, comment):
    if CLAIM.search(comment):
        yield "2-claim"
    if re.search(rb"\d", comment):
        yield "4-doc-number"
    if path.endswith(("_smoke.c", "_concurrent.c", "_roads.c")) and OUTPUT.search(code):
        yield "3-output"
    if path == "src/jit.c":
        yield "1-jit"
    elif path in ("src/vm.c", "src/vm_jit.c"):
        yield "1-vm"
    elif path == "src/eigenscript.c" or OWN.search(code):
        yield "1-ownership"


def ranges(numbers):
    for _, run in groupby(enumerate(numbers), lambda pair: pair[1] - pair[0]):
        values = [n for _, n in run]
        yield str(values[0]) if len(values) == 1 else f"{values[0]}-{values[-1]}"


def inventory(rev):
    rows = defaultdict(list)
    for raw in git("ls-tree", "-z", "--name-only", rev + ":src").split(b"\0"):
        if not raw.endswith((b".c", b".h")):
            continue
        path = "src/" + raw.decode()
        source = git("show", rev + ":" + path)
        lines = source.split(b"\n")
        functions, comments = regions(source)
        old = list(old_lines(rev, path))
        rows["file", path, "*"] = old
        for i in old:
            function = functions.get(i, "<file-scope>")
            rows["function", path, function].append(i)
            for rank in ranks(path, lines[i - 1], comments.get(i, b"")):
                rows[rank, path, function].append(i)
    print("group\tpath\tfunction\tcount\tlines")
    for key, numbers in sorted(rows.items()):
        print(*key, len(numbers), ",".join(ranges(numbers)), sep="\t")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("revision", nargs="?", default="HEAD")
    args = parser.parse_args()
    if git("rev-parse", "--is-shallow-repository").strip() == b"true":
        sys.exit("Full history required. Run git fetch --unshallow.")
    inventory(git("rev-parse", "--verify", "--end-of-options",
                  args.revision + "^{commit}").decode().strip())
