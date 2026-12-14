"""Check the first identifier in each inline code span against src/ (#2666)."""
import html
import re
import sys
from pathlib import Path

try:
    from cmarkgfm import github_flavored_markdown_to_html
except ImportError:
    sys.exit("Install cmarkgfm as described in CONTRIBUTING.md")

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
DOCS = ROOT / "docs"
REGISTER = TOOLS / "doc_spans.txt"
WORD = re.compile(r"\b[A-Za-z_]\w*", re.ASCII)


def parse(markdown):
    # Let cmark-gfm do all block, escape and delimiter recognition. Its safe
    # renderer suppresses raw HTML. Discard block code before reading inline
    # tags, and unescape only *after* extraction (literal tags are data).
    rendered = github_flavored_markdown_to_html(markdown)
    inline = re.sub(r"<pre\b[^>]*>.*?</pre>", "", rendered, flags=re.S)
    tag = re.compile(r"<code\b[^>]*>(.*?)</code>", re.S)
    bodies = [html.unescape(body) for body in tag.findall(inline)]
    # A stray delimiter can shift every pair without reducing the count.
    # Escaped literal ticks may survive as prose. Inline and block code
    # have already been removed from the rendered text.
    stray = "`" in tag.sub("", inline)
    if stray and "\\`" in markdown:
        # Mark actual escapes in a diagnostic render only. A closing
        # delimiter after two backslashes (SPEC.md) is not escaped, and
        # escapes in code blocks cannot offset a stray tick elsewhere.
        marker = "DOC_LITERAL_TICK"
        while marker in markdown:
            marker += "_"
        marked = re.sub(r"(?<!\\)((?:\\\\)*)\\`",
                        lambda m: m[1] + marker + "\\`", markdown)
        rendered = github_flavored_markdown_to_html(marked)
        prose = tag.sub("", re.sub(r"<pre\b[^>]*>.*?</pre>", "", rendered, flags=re.S))
        stray = "`" in prose.replace(marker + "`", "")
    return bodies, stray


# Full spellings of non-runtime references. Keep the flag and checkpoint
# suffixes significant: e.g. a bare call to burst still needs a source word.
# These references can vary between a PR branch and its merge group.
EXACT = {
    "CI.md": {"sha_pinning_required",
              *(TOOLS / "werror_flags.txt").read_text(encoding="utf-8").split()},
    "PREDICATES.md": {
        "FINDINGS.md",  # linked dynamics document
        # tools/observer_oracle/corpus.json checkpoints
        "burst@144", "burst@149", "noise_below_s1@100", "noise_below_s1@300",
        "noise_below_s2@300", "noise_tiny_s3@300",
    },
}


def names(bodies, exact=()):
    return [span if span in exact else match.group()
            for span in bodies if (match := WORD.search(span))]


def source_words():
    words = set()
    for path in (ROOT / "src").rglob("*.[ch]"):
        # Reference text must not attest to its own identifiers.
        if path.name in {"lsp_builtin_index.h", "lsp_stdlib_index.h"}:
            continue
        for line in path.read_text(encoding="utf-8").splitlines():
            if not line.lstrip().startswith("/* @api "):
                words.update(WORD.findall(line))
    return words


def problems(cited, floor, allowed, source):
    if len(cited) < floor:
        yield f"examined {len(cited)} names, expected at least {floor}"
    missing = set(cited) - source
    for name in sorted(missing - allowed):
        yield f"{name} absent from source and this file's exceptions"
    for name in sorted(allowed - missing):
        yield f"retire obsolete exception {name}"


def witnesses(source):
    # Ordered inline code from gh api markdown -f mode=gfm -f
    # text="$(cat tools/doc_spans_fixture.md)" (exclude pre/code).
    expected = ["bare", "call of [x]", "wrapped of [x]", "double of [`x`]",
                "after", "a & b", "cell"]
    actual, _ = parse((TOOLS / "doc_spans_fixture.md").read_text(encoding="utf-8"))
    if actual != expected:
        yield f"GitHub fixture differs: {actual!r}"
    for fault in ("`missing_2666 of [x]`", "`missing_2666\nof [x]`",
                  "stray ` before `missing_2666` and `print`"):
        floor = 2 if fault.startswith("stray") else 1
        bodies, stray = parse(fault)
        if not stray and not list(problems(names(bodies), floor, set(), source)):
            yield f"missed planted fault {fault!r}"
    if parse(r"Escaped \` before `print`")[1]:
        yield "rejected an escaped backtick"
    if not parse(r"Backslash `\\` and form `of `missing_2666`")[1]:
        yield "a backslash example masked an unrelated stray delimiter"
    if not list(problems(["print"], 2, set(), source)):
        yield "missed shrink"
    # Remove one word from the source index, leaving the real doc unchanged.
    builtin = names(parse((DOCS / "reference/BUILTINS.md").read_text(encoding="utf-8"))[0])
    absent = set(builtin) - source
    if not list(problems(builtin, 0, absent, source - {"sandbox_run"})):
        yield "missed removal of sandbox_run"


def main():
    source = source_words()
    errors = list(witnesses(source))
    register = {}
    for line in REGISTER.read_text(encoding="utf-8").splitlines():
        if line and not line.startswith("#"):
            file, floor, *exceptions = line.split()
            if file in register:
                errors.append(f"duplicate registration: {file}")
            register[file] = int(floor), set(exceptions)
    total = 0
    roots = [DOCS] + [DOCS / group for group in
                      ("guide", "reference", "explanation", "internals")]
    for path in sorted(p for folder in roots for p in folder.glob("*.md")):
        bodies, stray = parse(path.read_text(encoding="utf-8"))
        if stray:
            errors.append(f"{path.name}: check unmatched backticks in prose")
        exact = EXACT.get(path.name, set())
        # Library declarations attest to the public names and parameters
        # used by this reference. Ignore documentation comments themselves.
        declared = set()
        if path.name == "STDLIB.md":
            for module in (ROOT / "lib").glob("*.eigs"):
                for line in module.read_text(encoding="utf-8").splitlines():
                    if line.startswith("define "):
                        declared.update(WORD.findall(line.split(" as:")[0]))
        cited = names(bodies, exact)
        total += len(cited)
        if path.name not in register:
            errors.append(f"{path.name}: register {len(cited)} names in {REGISTER.name}")
        floor, allowed = register.pop(path.name, (0, set()))
        errors.extend(f"{path.name}: {error}" for error in
                      problems(cited, floor, allowed, source | exact | declared))
    errors.extend(f"missing doc: {name}" for name in register)
    for error in errors:
        print(f"doc-spans: FAIL: {error}")
    print(f"doc-spans: examined {total} names, {len(errors)} failures")
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
