#!/usr/bin/env python3
"""Derive the eigenscript executable names a consumer checkout INVOKES.

Used by tools/consumer_acceptance.sh (milestone M1, #1213). Round 2 derived
the name set from every `eigenscript[-a-z0-9]*` TOKEN in every text file, so
prose, a Dockerfile path, a skill name in CLAUDE.md, a bench JSON key and a
release-asset URL all became declared prerequisites and would have marked
three live consumers UNRUNNABLE for documentation rather than for an
invocation. Measured on 2026-09-21 against the real ecosystem:

    ouroboros   eigenscript-src (a Dockerfile path), eigenscript-aot-compiler-engineer
                (a skill name in CLAUDE.md), eigenscript-probe / -original /
                -missing-reuse (bench JSON)
    iLambdaAi   eigenscript-full-from-env (a comment), eigenscript-full-linux-x86
                (a release-asset URL)
    Tidepool    eigenscript-gfx-binary (a usage line)

A name enters the set only from an INVOCATION POSITION:

  (a) shell text -- `*.sh`, an extensionless file with a `#!` shell line,
      Makefile recipe lines, and the `runCmd` of a workflow -- the first
      word of a simple command, or the word after exec / env / nohup /
      other launchers in tools/_shell_wrappers.py (including `command -v`),
      or the value of a variable assignment (`EIGS=eigenscript-full`,
      `export EIGENSCRIPT_BIN=eigenscript-full`) or of a `${VAR:-default}`
      expansion, or a literal word in the LIST of a `for`/`select` (the
      values the loop body runs), or an element of an array assignment
      (`BINS=(eigenscript-full eigenscript-gfx)`). Expansions around the
      COMMAND word are read as empty, which is what bash runs when they
      are: a word that is nothing but expansions is read past (`$TMO
      eigenscript-full`, `"${wrap[@]}" eigenscript-full`), and one written
      against the name is dropped (`${TMO:+$TMO }eigenscript-full`,
      `$(Q)eigenscript-full` in a recipe, `eigenscript-full${EXE}`). A
      value is read the same way (`BIN=${PFX}eigenscript-full`), except
      one that appends to its own variable: `LIST="${LIST:+$LIST,}
      eigenscript-full"` and `LIST+=...` build a string. The word after
      an expansion that belongs to another command is an argument (`echo
      ${X} eigenscript-full`), and so is the word after a flag (`$CC -o
      eigenscript-full x.c`). The body of a `$(...)` or `` `...` ``
      substitution is itself shell and is scanned recursively, INCLUDING
      inside double quotes, so the ordinary `BIN="$(command -v
      eigenscript-full)"` idiom derives the name (round 7 derived it only
      unquoted). Comments (`#` outside quotes) and heredoc BODIES are
      stripped before tokenising; a heredoc OPENER is `<<`/`<<-` outside
      quotes and not part of `<<<` -- round 7 read a here-string
      (`tr a-z A-Z <<< hello`) and a quoted `"see <<EOF above"` as openers
      and swallowed the rest of the file as a heredoc body.
      The shell passed to `bash -c` is an argument of another interpreter.
      Its expansion environment and positional arguments are not evaluated:
      write `exec -a name eigenscript-full x` directly for a visible invocation.
  (b) Python -- a string literal that is the first element of a
      `subprocess.*` / `os.system` / `os.exec*` / `shutil.which` argument,
      or the default of `os.environ.get("X", "eigenscript-y")`. A
      shell=True / os.system string is re-scanned as shell text.
  (c) `.eigs` -- the first string literal of an exec-family builtin call:
      `exec_capture of ["cmd", ...]`
      (docs/reference/BUILTINS.md), including the timeout form
      `exec_capture of [["cmd", ...], seconds]`.

Prose, comments, JSON, YAML values other than runCmd, URLs and any token
containing `/` are NOT invocations. Every rejected occurrence is reported so
the choice is visible rather than silent.

The same scan also extracts every PATH EDIT (#1213 rounds 5-6). Round 6
matches the SUBSTRING, not the syntactic position: ANY occurrence of
`PATH=`, `PATH+=`, `PATH :=` or `PATH ?=` -- word-bounded on the left, so
MANPATH / PYTHONPATH / GITHUB_PATH do not match -- ANYWHERE in a scanned
text line is a PATH edit. Comments and heredoc BODIES are scanned; a
Makefile is scanned in FULL (a top-level `export PATH := ...` sets every
recipe's PATH); `.eigs` STRING LITERALS are scanned; a workflow is scanned
at its runCmd. `$GITHUB_PATH` appends are extracted as before. Round 5
matched a position list (line start, `;&|(`, `export`/`declare -x`/
`typeset -x`) and Fable r5 walked through six holes in one run --
`env PATH=/abs:$PATH cmd`, `exec env PATH=...`, `bash -c 'PATH=...'`, a
heredoc body, a Makefile top-level export, and `~user/...`. A position
list always has a next hole; a substring does not.

THE PRICE, stated: the rule is over-broad in the SAFE direction. A line
that merely NAMES a PATH edit -- a comment, a usage string, a README
example inside a `.sh` -- makes that consumer's row FAIL by name. It
refuses a row it could have run; it never runs a row it should have
refused. Likewise, a runtime named in a `case` pattern remains a candidate
even in a print-only arm because a dispatcher can run the matched name.

Each added component is reported RAW -- resolving it (absolute? `~user`?
on this box? inside the row's own scratch?) is the harness's job, which is
the only place that knows $SHIM/$FARM/$HOME. `$PATH`, `${PATH}` and
`$(PATH)` are not added components. The residual is now only a component
COMPUTED at runtime (`PATH="$(cat dir.txt):$PATH"`, `$SOMEVAR`) or an edit
made through a non-shell API (`os.environ["PATH"] = ...`).

Output, one record per line, on stdout:

    variant|<name>|<relpath>:<line>      an invocation position
    excluded|<name>|<relpath>:<line>     an occurrence that is not one
    pathedit|<component>|<relpath>:<line>  a directory added to PATH
    examined|<files>|<occurrences>       the enumeration's own witness
    pathexamined|<files>|<edits>         the PATH scan's own witness

`variant` records are emitted in first-seen order, deduplicated by name.
`excluded` records are deduplicated by name and only for names that never
appear in an invocation position (a name invoked somewhere is a variant,
full stop). `eigenscript` itself is never reported as excluded: it is
always a candidate.

    tools/_derive_variants.py DIR
    tools/_derive_variants.py --selftest
"""
import os
import re
import sys
from functools import lru_cache

from _shell_wrappers import WRAPPERS, WrapperArguments
from _python_execution import EXECUTION_CALL_NAMES, name_of
from _shell_tokens import (ShellLexError, TokenizerGap, assignment_split,
                           emptied, expansion_only, group_lines, parsed_prefix, tokenize,
                           tokenize_file, tokenize_prefix, unquote)

NAME_RE = re.compile(r"eigenscript(?:-[a-z0-9]+)*")
FULL_NAME_RE = re.compile(r"^eigenscript(?:-[a-z0-9]+)*$")

ASSIGN_KEYWORD = {"export", "declare", "typeset", "readonly", "local"}
KEYWORDS = {
    "if", "then", "else", "elif", "fi", "while", "until", "do", "done",
    "case", "esac", "for", "select", "function", "in", "!", "{", "}",
    "(", ")", "[[", "]]", "coproc",
}

SHELL_SHEBANG = re.compile(r"^#!.*\b(ba|da|k|z|a)?sh\b")
DEFAULT_EXPANSION = re.compile(r"\$\{[A-Za-z_][A-Za-z0-9_]*(?::?[-=])([^}]*)\}")
EIGS_CALL_RE = re.compile(
    r"\bexec_capture\s+of\s*\(?\s*\[\s*\[?\s*[\"']([^\"']*)[\"']"
)


@lru_cache(maxsize=8192)
def _unquote(word):
    out = []
    i = 0
    n = len(word)
    while i < n:
        c = word[i]
        if c == "'":
            j = word.find("'", i + 1)
            if j < 0:
                out.append(word[i + 1:])
                break
            out.append(word[i + 1:j])
            i = j + 1
        elif c == '"':
            j = i + 1
            while j < n and word[j] != '"':
                if word[j] == "\\":
                    j += 1
                j += 1
            out.append(word[i + 1:j])
            i = j + 1
        elif c == "\\" and i + 1 < n:
            out.append(word[i + 1])
            i += 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


# Comments, here-document bodies, quoting and substitution bodies are read by
# the shared tokenizer (tools/_shell_tokens.py), which tools/shell_oracle.py
# checks against bash and dash.  The line scanner this replaced carried one
# guard per incident (rounds 7-9, #1213): a here-string `<<<` and a quoted
# `"<<EOF"` read as openers swallowing the file; a `<<` inside a quoted `$(`
# read as text; a quoted `"$(command -v eigenscript-full)"` never scanned.
# Each of those is now an incident row the oracle replays (INCIDENTS), not a
# local patch.  Text the shell cannot tokenize is read up to the line where it
# stops, as bash executes what it parsed before a syntax error.


def shell_token_lines(text, filename=None):
    """Yield (lineno, tokens) per logical command line: comments, line
    continuations and here-document BODIES removed (a body is data; the
    substitutions an unquoted body expands hang off its `<<` token), a quoted
    string or substitution spanning lines whole.

    The tokens are the ones the shell reads IN CONTEXT.  The scanners used to
    join each line's tokens back into text and tokenize that text again on
    its own, which reads a word by the wrong rules whenever the rule depends
    on what came before it: a case pattern `x[*)` is a pattern in its `case`
    and an unterminated subscript alone -- the second reading stopped, and
    the line's commands went unread."""
    if filename is None:
        return parsed_prefix(text)
    # Whole files get the gap check and use its tokens for the reading.
    return group_lines(tokenize_file(text, filename))


def _raw_words(fragment):
    """Words of a RAW line fragment, which may be a comment, a here-document
    body or YAML: the tokenizer's words where the fragment tokenizes, a plain
    blank split where it does not.  Over-broad, never empty-handed."""
    try:
        return [t.text for t in tokenize(fragment) if t.kind != "newline"]
    except ShellLexError:
        return fragment.split()


SEPARATORS = {";", ";;", ";&", ";;&", "|", "|&", "||", "&&", "&", "(", ")",
              "$(", "`", "{", "}"}


@lru_cache(maxsize=8192)
def _runtime_name(raw):
    """RAW (a word as written) if it spells a runtime name once its quotes
    are removed -- by this file's own reading, or by the shell's
    (tokenizer's): `$'eigenscript-full'` is the name too.  Else None."""
    for reading in (_unquote(raw), unquote(raw)):
        reading = reading.strip()
        if FULL_NAME_RE.match(reading):
            return reading
    return None


@lru_cache(maxsize=8192)
def _command_name(raw):
    """RAW -- a command word, or a value a later `$VAR` runs -- if it is a
    runtime name: it spells one (_runtime_name), or does once its expansions
    are taken as empty, which is what bash runs when they are:
    `${TMO:+$TMO }eigenscript-full`, `$(Q)eigenscript-full` (a Makefile
    recipe), `eigenscript-full${EXE}`.

    (The line splitter this file used to have cut a word at `{`, `}`, `(`,
    `)` and a backquote, so it read the first two forms by accident, when
    they were not quoted, and never the third.)"""
    name = _runtime_name(raw)
    if name:
        return name
    bare = (emptied(raw) or "").strip()
    return bare if FULL_NAME_RE.match(bare) else None


_APPEND_SUFFIX = re.compile(r"(?:\[.*?\])?\+=")
_EXPANDED_NAME = re.compile(r"\$\{?[#!]?([A-Za-z_][A-Za-z0-9_]*)")


def _appends_to_itself(tok, name, value):
    """Whether the assignment TOK (NAME=VALUE as written) builds on NAME's
    own value: `NAME+=...`, or a value that expands NAME.  Such a value is a
    list or a message being put together -- `mutated="${mutated:+$mutated,}
    eigenscript-full"` in tools/consumer_acceptance.sh -- and is a runtime
    name only where it is literally one."""
    if tok.startswith(name) and _APPEND_SUFFIX.match(tok, len(name)):
        return True
    if name not in value:
        return False
    found = []
    unquote(value, found)
    return any(match[1] == name for expr in found for match in _EXPANDED_NAME.finditer(expr))


def _array_elements(value):
    """The element words of a compound assignment's value `( ... )`, a
    `[key]=` in front of one dropped; [] for any other value."""
    if not (value.startswith("(") and value.endswith(")")):
        return []
    try:
        toks = tokenize_prefix(value[1:-1])
    except ShellLexError:
        return []
    out = []
    for t in toks:
        if t.kind != "word":
            continue
        text = t.text
        if text.startswith("[") and "]=" in text:
            text = text.split("]=", 1)[1]
        out.append(text)
    return out


def scan_shell(text, hits, path, line_offset=0, *, whole_file=False):
    """Record (name, lineno) for every invocation position in shell text."""
    try:
        lines = shell_token_lines(text, path if whole_file else None)
    except TokenizerGap as gap:
        print(f"derive-variants: INSTRUMENT ERROR: {gap}", file=sys.stderr)
        sys.exit(2)
    for lineno, toks in lines:
        scan_shell_tokens(toks, hits, path, lineno + line_offset)


def _could_spell_runtime(text):
    # Every runtime name has a g and a p. Quote removal and empty expansions
    # can join pieces; only backslash escapes can supply a missing letter.
    return ("g" in text and "p" in text) or "\\" in text


def scan_shell_tokens(toks, hits, path, lineno, depth=0):
    # A substitution in a here-document body need not occur in its token text.
    if not any(_could_spell_runtime(t.text) or any(map(_could_spell_runtime, t.subst))
               for t in toks):
        return
    first = len(hits)
    _scan_positions(toks, hits, path, lineno, depth)
    # The tokenizer says which word each simple command RUNS (role 'command';
    # tools/shell_oracle.py checks that against what bash executes).  The
    # position rules above are this file's own and over-broad on purpose;
    # they must never see LESS than that: `coproc eigenscript-full x` and
    # `$'eigenscript-full' x` are commands the rules above do not know.
    for t in toks:
        if t.kind == "word" and t.role == "command":
            name = _command_name(t.text)
            if name and (name, path, lineno) not in hits[first:]:
                hits.append((name, path, lineno))


def _scan_positions(toks, hits, path, lineno, depth):
    cmdpos = True
    prefix = None
    # CA-GUARD:for-list
    # ROUND 8, finding 5b (measured): `for b in eigenscript-full
    # eigenscript-gfx; do "$b" x; done` derived []. The words of a `for`
    # list are the values the loop body RUNS, so a literal runtime name
    # there is an invocation position exactly like an assignment's value.
    for_state = 0
    # CA-GUARD:end-for-list
    # CA-GUARD:case-pattern
    # Keep pattern tokens in the position scan (#2561). In
    # `case "$1" in eigenscript-doc) "$1" x ;; esac` the pattern is the
    # only literal name of the runtime the arm invokes.
    # CA-GUARD:end-case-pattern
    # A redirection's target is a file name, not a command; the command
    # position is unchanged by it (`< <(c) cmd`, `< f cmd` run `cmd`).
    skip_target = False
    # The word before this one was nothing but expansions (see below).
    after_expansion = False
    for t in toks:
        tok = ";" if t.kind == "newline" else t.text
        # CA-GUARD:subst-body
        # The bodies of `$(...)`, `` `...` `` and `<(...)` are SHELL wherever
        # they sit -- inside double quotes (ROUND 8, finding 5:
        # `BIN="$(command -v eigenscript-full)"` derived nothing), in a
        # redirection's target, in an unquoted here-document's body -- so the
        # tokenizer records them on the token and every one is scanned.
        if depth < 4:
            for body in t.subst:
                scan_shell_tokens(tokenize_prefix(body), hits, path, lineno, depth + 1)
        # CA-GUARD:end-subst-body
        if tok in SEPARATORS:
            cmdpos = True
            prefix = None
            for_state = 0
            after_expansion = False
            continue
        if t.kind == "redir":
            skip_target = True
            continue
        # ${VAR:-eigenscript-x} defaults are invocation-shaped wherever
        # they appear: the value is what a later `$VAR` runs.
        for dflt in DEFAULT_EXPANSION.findall(tok):
            cand = _runtime_name(dflt)
            if cand:
                hits.append((cand, path, lineno))
        if skip_target:
            skip_target = False
            continue
        if not cmdpos and not for_state:
            continue
        word = _runtime_name(tok) or _unquote(tok)
        if for_state:
            if for_state == 1:            # the loop variable
                for_state = 2
                continue
            if for_state == 2:            # the `in` that opens the list
                for_state = 3 if word == "in" else 0
                continue
            if word in ("do", "done"):    # the list is over
                for_state = 0
                cmdpos = True
                continue
            listed = _command_name(tok)   # what `"$v" x` runs in the body
            if listed:
                hits.append((listed, path, lineno))
            continue
        if prefix and (prefix.no_command or prefix.needs_value):
            # An option value can itself look like a command or an assignment.
            prefix.consume(word)
            continue
        if word in KEYWORDS or word in ASSIGN_KEYWORD:
            # a keyword, or `export`/`local`/..., keeps the command
            # position open for the word or assignment that follows
            if word in ("for", "select"):
                for_state = 1
            continue
        # An assignment word is what bash's own test says it is, on the word
        # as written: NAME=, NAME+=, NAME[subscript]=, NAME[subscript]+=, the
        # subscript closed where bash closes it.  (A regex that stopped at the
        # first `]` lost the command after `m[${k[1]}]=<(c) cmd`: DevBox on
        # #2559.)  The same test on the UNQUOTED word is kept beside it: an
        # operand of `env`/`export`/`sudo` is read after quote removal
        # (`export "X=v"`), and for a bare `"A=1" cmd` -- where bash runs a
        # command named `A=1` -- reading on is over-broad, which is this
        # file's safe direction.
        assigned = assignment_split(tok) or assignment_split(word)
        if assigned:
            # The value of an assignment is what a later `$VAR` runs; so is
            # every element of an array (`BINS=(eigenscript-full
            # eigenscript-gfx)`; the old splitter saw the first one only,
            # because it cut at the parenthesis).  A value that appends to
            # its own variable is read literally.
            literal = _appends_to_itself(tok, assigned[0], assigned[1])
            for value in [assigned[1]] + _array_elements(assigned[1]):
                val = _runtime_name(value) if literal else _command_name(value)
                if val:
                    hits.append((val, path, lineno))
            continue  # assignment prefix: still a command position
        if prefix and prefix.duration and expansion_only(tok):
            # A variable can supply timeout's required duration.
            prefix.consume(word, expansion=True)
            continue
        if expansion_only(tok):
            # `$TIMEOUT cmd`, `${WRAP:+nice} cmd`, `$(maybe) cmd`,
            # `"${wrap[@]}" cmd`: a word that is nothing but expansions holds
            # a wrapper or nothing at all, and either way the word after it
            # is what ends up run (bash runs it itself when the expansion is
            # empty).  Such a word is read as if it were not there.  The old
            # splitter did that only by accident, by cutting at `{`, `}`,
            # `(` and a backquote: `${T} cmd` but not `$T cmd`.
            after_expansion = True
            continue
        if after_expansion:
            after_expansion = False
            if word.startswith("-") and not prefix:
                # `$CC -Wall -o eigenscript x.c`: a flag right after it says
                # the expansion holds a program and these are its operands.
                # (With the expansion empty bash would run `-Wall`.)
                cmdpos = False
                continue
        if emptied(tok):
            # `${TMO:+$TMO }eigenscript-full`, `${TMO:+$TMO }env A=1 cmd`:
            # the word bash runs when the expansion written against it is
            # empty -- the name, or a wrapper.
            word = emptied(tok)
        if prefix:
            if prefix.consume(word):
                continue
            prefix = None
        elif word.startswith("-"):
            continue
        if word in WRAPPERS:
            # This reader also counts a command -v lookup as a prerequisite.
            prefix = WrapperArguments(word, include_lookup=True)
            continue
        if FULL_NAME_RE.match(word):
            hits.append((word, path, lineno))
        cmdpos = False


# CA-GUARD:path-edit-substring
# ROUND 6, the class change. Round 5 matched a PATH assignment by
# SYNTACTIC POSITION -- line start, `;&|(`, or export / declare -x /
# typeset -x immediately before `PATH=` -- over comment-stripped,
# heredoc-stripped lines, and in a Makefile over TAB-indented recipe
# lines only. Every hole Fable r5 measured is a position that list does
# not name: `env PATH=/abs:$PATH cmd`, `exec env PATH=...`,
# `bash -c 'PATH=/abs:$PATH cmd'`, a heredoc BODY fed to `bash`, a
# Makefile TOP-LEVEL `export PATH := /abs:$(PATH)`, and `~user/...`.
# A position list always has a next hole, so the rule is now the
# SUBSTRING: any occurrence of `PATH=`, `PATH+=`, `PATH :=` or `PATH ?=`
# -- word-bounded on the LEFT so MANPATH / PYTHONPATH / GITHUB_PATH do
# not match -- ANYWHERE in any scanned text line, comments and heredoc
# bodies included, is a PATH edit.
# THE PRICE, stated rather than hidden: a line that merely NAMES a PATH
# edit (a comment, a usage string, a README example living inside a
# `.sh`) makes its consumer's row FAIL|path-edit:<dir> by name. That is
# over-broad in the SAFE direction -- it refuses a row it could have run,
# it never runs a row it should have refused. Selftest row
# `path-edit-comment-is-over-broad` documents it.
# What stays a residual: a component COMPUTED at run time -- `$(...)`, or
# a `$VAR` other than $HOME/$PWD/$PATH -- is not a literal directory, so
# nothing resolves it. Plant path-edit-computed pins that.
PATH_EDIT_RE = re.compile(r"(?:^|[^A-Za-z0-9_])PATH\s*(?:\+=|:=|\?=|=)")
# CA-GUARD:end-path-edit-substring
GITHUB_PATH_RE = re.compile(r">>\s*[\"']?\$\{?GITHUB_PATH\}?[\"']?")


def _value_after(line, start):
    """The single shell WORD beginning at `start` (quotes respected)."""
    i = start
    n = len(line)
    out = ""
    while i < n and line[i] in " \t":
        i += 1
    while i < n:
        c = line[i]
        if c in " \t;&|<>)":
            break
        if c in "'\"":
            q = c
            j = i + 1
            while j < n:
                if line[j] == "\\" and q == '"' and j + 1 < n:
                    j += 2
                    continue
                if line[j] == q:
                    break
                j += 1
            out += line[i:min(j + 1, n)]
            i = j + 1
            continue
        if c == "\\" and i + 1 < n:
            out += line[i:i + 2]
            i += 2
            continue
        if c == "$" and i + 1 < n and line[i + 1] == "(":
            depth = 1
            j = i + 2
            while j < n and depth:
                if line[j] == "(":
                    depth += 1
                elif line[j] == ")":
                    depth -= 1
                j += 1
            out += line[i:j]
            i = j
            continue
        out += c
        i += 1
    return out


def _components(value):
    """Split a PATH value on `:` OUTSIDE quotes and command substitutions."""
    parts = []
    cur = ""
    i = 0
    n = len(value)
    quote = None
    depth = 0
    while i < n:
        c = value[i]
        if quote:
            cur += c
            if c == "\\" and quote == '"' and i + 1 < n:
                cur += value[i + 1]
                i += 2
                continue
            if c == quote:
                quote = None
            i += 1
            continue
        if c in "'\"":
            quote = c
            cur += c
            i += 1
            continue
        if c == "$" and i + 1 < n and value[i + 1] == "(":
            depth += 1
            cur += value[i:i + 2]
            i += 2
            continue
        if depth and c == ")":
            depth -= 1
            cur += c
            i += 1
            continue
        if c == ":" and depth == 0:
            parts.append(cur)
            cur = ""
            i += 1
            continue
        cur += c
        i += 1
    parts.append(cur)
    return parts


def _record_components(value, edits, path, lineno):
    # Unquote FIRST: `export PATH="/a/two:$PATH"` is one shell WORD, and its
    # components are only visible after the quotes come off.
    for raw in _components(_unquote(value)):
        comp = raw.strip()
        if not comp:
            continue
        if comp in ("$PATH", "${PATH}", "$(PATH)"):
            continue
        if "|" in comp or "\n" in comp:
            continue
        edits.append((comp, path, lineno))


def scan_path_edits(text, edits, path, line_offset=0):
    """Record (component, path, lineno) for every directory ADDED to PATH.

    Fable r4 check 3: `export PATH=/home/jon/.local/bin:$PATH` inside a
    consumer's own command reached the developer's REAL stale runtime while
    the row read PASS. The farm takes stale files out of reach only for the
    PATH the harness hands the row; a consumer that names an absolute
    directory reaches past it. So the edit is refused BY NAME instead.
    """
    # RAW lines, not shell_lines(): round 6 scans COMMENTS and HEREDOC
    # BODIES too. `bash <<EOF` + `export PATH=/abs:$PATH` is a command the
    # consumer runs, and dropping the body made it invisible (Fable r5).
    for i, line in enumerate(text.split("\n")):
        lineno = i + 1
        for m in PATH_EDIT_RE.finditer(line):
            _record_components(
                _value_after(line, m.end()), edits, path, lineno + line_offset
            )
        gm = GITHUB_PATH_RE.search(line)
        if gm:
            # `echo "/opt/x/bin" >> $GITHUB_PATH` -- the appended word is the
            # component. Take every quoted or bare word before the redirect
            # that is not the command itself.
            head = line[:gm.start()]
            toks = _raw_words(head)
            for tok in toks[1:]:
                if tok in SEPARATORS or tok.startswith("-"):
                    continue
                _record_components(tok, edits, path, lineno + line_offset)


def scan_makefile_path_edits(text, edits, path):
    """EVERY line, not only the TAB-indented recipe lines. A TOP-LEVEL
    `export PATH := /abs:$(PATH)` sets the PATH of every recipe in the
    file and was invisible to round 5 (Fable r5 shape `make_export`)."""
    for i, line in enumerate(text.split("\n")):
        if line.startswith("\t"):
            # `$$PATH` in a recipe is what make hands the shell as `$PATH`.
            body = line[1:].lstrip("@-+").replace("$$", "$")
        else:
            body = line
        scan_path_edits(body, edits, path, line_offset=i)


EIGS_STR_RE = re.compile(r"\"([^\"\n]*)\"|'([^'\n]*)'")


def scan_eigs_path_edits(text, edits, path):
    """A `.eigs` program can only edit PATH through a STRING it hands an
    exec-family builtin, so its STRING LITERALS are the scanned text."""
    for i, line in enumerate(text.split("\n")):
        for m in EIGS_STR_RE.finditer(line):
            lit = m.group(1) if m.group(1) is not None else m.group(2)
            if not lit:
                continue
            scan_path_edits(lit, edits, path, line_offset=i)


def scan_yaml_path_edits(text, edits, path):
    """Only the runCmd is a command in a workflow. A `$GITHUB_PATH` append in
    an ordinary `run:` step is NOT the acceptance command and is not scanned
    -- EigenGauntlet and EigenMiniSat both have one, and both build the
    runtime there rather than reaching a stale one."""
    here = os.path.dirname(os.path.abspath(__file__))
    if here not in sys.path:
        sys.path.insert(0, here)
    try:
        from _extract_runcmd import extract_all
    except Exception:
        return
    for pos, cmd in extract_all(text):
        lineno = text.count("\n", 0, pos) + 1
        scan_path_edits(cmd, edits, path, line_offset=lineno - 1)


def scan_python(text, hits, path):
    import ast

    try:
        tree = ast.parse(text)
    except SyntaxError:
        return
    def literal(node):
        if isinstance(node, ast.Constant) and isinstance(node.value, str):
            return node.value
        return None

    def record(val, lineno):
        if val is None:
            return
        val = val.strip()
        if FULL_NAME_RE.match(val):
            hits.append((val, path, lineno))
        elif " " in val or "\t" in val:
            # a shell string: re-scan it in command position
            scan_shell(val, hits, path, line_offset=lineno - 1)

    for node in ast.walk(tree):
        if not isinstance(node, ast.Call):
            continue
        fname = name_of(node.func)
        if fname == "get" and isinstance(node.func, ast.Attribute):
            # os.environ.get("EIGS", "eigenscript-full")
            if len(node.args) >= 2:
                val = literal(node.args[1])
                if val is not None and FULL_NAME_RE.match(val.strip()):
                    hits.append((val.strip(), path, node.lineno))
            continue
        if fname not in EXECUTION_CALL_NAMES:
            continue
        if not node.args:
            continue
        first = node.args[0]
        if isinstance(first, (ast.List, ast.Tuple)):
            if first.elts:
                record(literal(first.elts[0]), node.lineno)
        else:
            record(literal(first), node.lineno)


def scan_eigs(text, hits, path):
    for i, line in enumerate(text.split("\n")):
        for m in EIGS_CALL_RE.finditer(line):
            cand = m.group(1).strip()
            if FULL_NAME_RE.match(cand):
                hits.append((cand, path, i + 1))


def scan_makefile(text, hits, path):
    """Makefile recipe lines (TAB-indented) are shell. Everything else in a
    Makefile is a variable or a prerequisite, not an invocation -- except a
    `VAR = eigenscript-x` assignment, which a recipe then runs."""
    for i, line in enumerate(text.split("\n")):
        if line.startswith("\t"):
            body = line[1:]
            body = body.lstrip("@-+")
            scan_shell(body, hits, path, line_offset=i)
        else:
            m = re.match(r"^\s*([A-Za-z_][A-Za-z0-9_]*)\s*[:?+]?=\s*(\S+)", line)
            if m and FULL_NAME_RE.match(m.group(2)):
                hits.append((m.group(2), path, i + 1))


def scan_yaml(text, hits, path):
    """Only the runCmd is a command in a workflow; every other value is
    configuration. Reuses the extractor so the two agree by construction."""
    here = os.path.dirname(os.path.abspath(__file__))
    if here not in sys.path:
        sys.path.insert(0, here)
    try:
        from _extract_runcmd import extract_all
    except Exception:
        return
    for pos, cmd in extract_all(text):
        lineno = text.count("\n", 0, pos) + 1
        scan_shell(cmd, hits, path, line_offset=lineno - 1)


def kind_of(path, head):
    base = os.path.basename(path)
    ext = os.path.splitext(base)[1]
    if ext in (".sh", ".bash", ".zsh"):
        return "shell"
    if ext == ".py":
        return "python"
    if ext == ".eigs":
        return "eigs"
    if ext in (".yml", ".yaml"):
        return "yaml"
    if ext == ".mk" or base in ("Makefile", "makefile", "GNUmakefile"):
        return "makefile"
    if ext == "" and SHELL_SHEBANG.match(head):
        return "shell"
    if ext == "" and head.startswith("#!") and "python" in head.split("\n")[0]:
        return "python"
    return ""


def derive(root):
    """Return (variants, excluded, files, occurrences, edits, pfiles)."""
    hits = []
    occurrences = []
    edits = []
    files = 0
    pfiles = 0
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = sorted(d for d in dirnames if d != ".git")
        for fn in sorted(filenames):
            full = os.path.join(dirpath, fn)
            if os.path.islink(full) and not os.path.exists(full):
                continue
            if not os.path.isfile(full):
                continue
            try:
                if os.path.getsize(full) > 4 * 1024 * 1024:
                    continue
                with open(full, "rb") as fh:
                    blob = fh.read()
            except OSError:
                continue
            if b"\0" in blob:
                continue
            has_eigs = b"eigenscript" in blob
            has_path = b"PATH" in blob
            if not has_eigs and not has_path:
                continue
            try:
                text = blob.decode("utf-8")
            except UnicodeDecodeError:
                text = blob.decode("latin-1")
            rel = os.path.relpath(full, root)
            head = text[:200]
            kind = kind_of(full, head)
            if has_eigs:
                files += 1
                for i, line in enumerate(text.split("\n")):
                    for m in NAME_RE.finditer(line):
                        occurrences.append((m.group(0), rel, i + 1))
                if kind == "shell":
                    scan_shell(text, hits, rel, whole_file=True)
                elif kind == "python":
                    scan_python(text, hits, rel)
                elif kind == "eigs":
                    scan_eigs(text, hits, rel)
                elif kind == "yaml":
                    scan_yaml(text, hits, rel)
                elif kind == "makefile":
                    scan_makefile(text, hits, rel)
            if has_path and kind in ("shell", "yaml", "makefile", "eigs"):
                pfiles += 1
                if kind == "shell":
                    scan_path_edits(text, edits, rel)
                elif kind == "yaml":
                    scan_yaml_path_edits(text, edits, rel)
                elif kind == "eigs":
                    scan_eigs_path_edits(text, edits, rel)
                else:
                    scan_makefile_path_edits(text, edits, rel)
    variants = []
    seen = set()
    for name, path, line in hits:
        if name in seen:
            continue
        seen.add(name)
        variants.append((name, path, line))
    excluded = []
    exseen = set()
    for name, path, line in occurrences:
        if name in seen or name in exseen or name == "eigenscript":
            continue
        exseen.add(name)
        excluded.append((name, path, line))
    ped = []
    pseen = set()
    for comp, path, line in edits:
        if comp in pseen:
            continue
        pseen.add(comp)
        ped.append((comp, path, line))
    return variants, excluded, files, len(occurrences), ped, pfiles, len(edits)


def selftest():
    import tempfile
    import shutil

    cases = [
        # (name, {relpath: content}, expected variant set)
        ("real-shapes-are-not-invocations", {
            "Dockerfile": "COPY . /opt/eigenscript-src\n",
            "CLAUDE.md": "route to the eigenscript-aot-compiler-engineer skill\n",
            "bench/out.json": '{"eigenscript-probe": 1, "eigenscript-original": 2,\n'
                              ' "eigenscript-missing-reuse": 3}\n',
            "scripts/note.sh": "# use eigenscript-full-from-env when set\n"
                               "curl -sL https://x/releases/eigenscript-full-linux-x86 -o /tmp/e\n"
                               "echo 'usage: eigenscript-gfx-binary prog.eigs'\n",
        }, set()),
        ("shell-first-word", {"run.sh": "#!/bin/sh\neigenscript-full work.eigs\n"},
         {"eigenscript-full"}),
        # #2559 (DevBox): a leading redirection's target and a subscript
        # assignment do not end the command position; a redirection target
        # is a file, never an invocation.
        ("shell-redirect-target-and-subscript-assignment", {"run.sh": (
            "#!/bin/bash\n"
            "< <(c20) eigenscript-ra x\n"
            "m[1]=<(c18) eigenscript-rb x\n"
            "< f eigenscript-rc x\n"
            "cat > eigenscript-not-run\n"
        )}, {"eigenscript-ra", "eigenscript-rb", "eigenscript-rc"}),
        # #2559 (DevBox on 61d65f6, then the execution oracle): each line
        # was put to bash, and bash ran the name on it -- or, for the two
        # `not-run` names, did not.  A subscript that holds a `]`; an
        # assignment after a redirection; `coproc`; a name in $'...'; the
        # $( ) of an unquoted here-document body; a here-document read below
        # the $( ) that opened it; a case pattern `x[*)`; single quotes in a
        # double-quoted ${x:-word}; `for (( ))` before a subscript with `<<`.
        ("shell-command-words-as-bash-runs-them", {"run.sh": (
            "#!/bin/bash\n"
            "m[${k[1]}]=<(c) eigenscript-sa x\n"
            "m[$[ 1 ]]=<(c) eigenscript-sb x\n"
            "m[$(a ${k[1]})]=<(c) eigenscript-sc x\n"
            "m[${k[1]}]=v eigenscript-sd x\n"
            "x=1 <f y=2 eigenscript-se x\n"
            "coproc eigenscript-sf x\n"
            "$'eigenscript-sg' x\n"
            "$'ei\\x67enscri\\x70t-sn' x\n"
            "cat <<E\n"
            "$(eigenscript-sh x)\n"
            "E\n"
            "x=$(cat <<'E')\n"
            "$(eigenscript-not-run x) it's\n"
            "E\n"
            "case $v in\n"
            "  x[*) eigenscript-si x ;;\n"
            "esac\n"
            ": \"${u:-'$(eigenscript-sj x)'}\" \"${s%'$(eigenscript-not-run-either x)'}\"\n"
            "for ((i=0;i<1;i++)); do a[1<<2]=x; eigenscript-sk x; done\n"
            "export \"EIGS=eigenscript-sl\"\n"
            "time -p eigenscript-sm x\n"
        )}, {"eigenscript-sa", "eigenscript-sb", "eigenscript-sc", "eigenscript-sd",
             "eigenscript-se", "eigenscript-sf", "eigenscript-sg", "eigenscript-sh",
             "eigenscript-si", "eigenscript-sj", "eigenscript-sk", "eigenscript-sl",
             "eigenscript-sm", "eigenscript-sn"}),
        # #2559 (the mutants and the line-shape differential): expansions
        # around the command word.  A word that is nothing but expansions
        # holds a wrapper or nothing, so the word after it is read; an
        # expansion written against the command word is taken as empty;
        # every element of an array is a value, and a value is read like a
        # command word.  Each line was put to bash with the variables unset
        # (`env` a function that runs its operand, `maybe` printing
        # nothing): bash ran ea-ef, eh, ei, ep and -- through the loop's
        # `"$b"` -- eq.  It did not run eg (`timeout $T`: the budget is in
        # the variable) or ej (a quoted variable is a word even when empty:
        # it holds the runner), and ek-eo and er are values.  The line
        # splitter this file used to have derived seven of the eighteen, by
        # accident: it cut words at `{`, `}`, `(`, `)` and a backquote, so
        # `${T} cmd` but not `$T cmd`, and the first element of an array
        # only.  The same cut made it derive the four `not-` names: the
        # argument of `echo`, a name with text in front of it (bash runs
        # `xeigenscript-not-run-either`), the operand of a flag, and a list
        # being built.
        ("shell-expansions-around-the-command-word", {"run.sh": (
            "#!/bin/bash\n"
            "$TMO eigenscript-ea x\n"
            "\"${wrap[@]}\" env A=1 eigenscript-eb x\n"
            "${TMO:+$TMO }eigenscript-ec x\n"
            "$(maybe)eigenscript-ed x\n"
            "eigenscript-ee${EXE} x\n"
            "`maybe` eigenscript-ef x\n"
            "timeout $T eigenscript-eg x\n"
            "v=1 $TMO ${NICE} eigenscript-eh x\n"
            "if $TMO eigenscript-ei x; then :; fi\n"
            "\"$RUNNER\" eigenscript-ej x\n"
            "BINS=(eigenscript-ek eigenscript-el \"eigenscript-em\" [3]=eigenscript-en)\n"
            "declare -a MORE=( a eigenscript-eo )\n"
            "coproc env A=1 eigenscript-ep x\n"
            "for b in a ${PFX}eigenscript-eq; do \"$b\" x; done\n"
            "BIN=\"${PFX}eigenscript-er\"\n"
            "echo ${TMO} eigenscript-not-run x\n"
            "x${TMO}eigenscript-not-run-either x\n"
            "${CC} -Wall -o eigenscript-not-an-operand x.c\n"
            "report=${report:+$report,}eigenscript-not-a-value\n"
        )}, {"eigenscript-ea", "eigenscript-eb", "eigenscript-ec", "eigenscript-ed",
             "eigenscript-ee", "eigenscript-ef", "eigenscript-eg", "eigenscript-eh",
             "eigenscript-ei", "eigenscript-ej", "eigenscript-ek", "eigenscript-el",
             "eigenscript-em", "eigenscript-en", "eigenscript-eo", "eigenscript-ep",
             "eigenscript-eq", "eigenscript-er"}),
        ("shell-exec-env-timeout-xvfb", {"run.sh": (
            "#!/bin/bash\n"
            "exec eigenscript-a x\n"
            "env FOO=1 eigenscript-b x\n"
            "timeout 30 eigenscript-c x\n"
            "timeout -k 5 30 eigenscript-d x\n"
            "xvfb-run -a eigenscript-e x\n"
            "command -v eigenscript-f\n"
        )}, {"eigenscript-a", "eigenscript-b", "eigenscript-c", "eigenscript-d",
             "eigenscript-e", "eigenscript-f"}),
        ("wrapper-option-operands", {"run.sh": (
            "#!/bin/sh\n"
            "nice -n 5 eigenscript-nice x\n"
            "timeout -s KILL 30 eigenscript-timeout x\n"
            "env -u V eigenscript-env x\n"
            "stdbuf -o L eigenscript-stdbuf x\n"
            "ionice -c 3 eigenscript-ionice x\n"
            "sudo -u nobody eigenscript-sudo x\n"
            "exec -a eigenscript-operand eigenscript-exec x\n"
            "env -u \"$VAR\" timeout --signal=KILL 30 nice -n5 eigenscript-nested x\n"
            "sudo -uV --list eigenscript-unexecuted\n"
            "ionice -p eigenscript-pid\n"
            "timeout ${EXTRA:-} -k 1 3 eigenscript-optional x\n"
            "env --split-string='A=x B=y' eigenscript-split x\n"
            "env -S 'echo already-running' eigenscript-arg\n"
            "xargs --max-lines eigenscript-lines x\n"
            "timeout --help eigenscript-help\n"
            "bash -c 'exec -a name eigenscript-in-string x'\n"
        )}, {"eigenscript-nice", "eigenscript-timeout", "eigenscript-env",
             "eigenscript-stdbuf", "eigenscript-ionice", "eigenscript-sudo",
             "eigenscript-exec", "eigenscript-nested", "eigenscript-optional",
             "eigenscript-split", "eigenscript-lines"}),
        ("shell-assignment-and-default", {"run.sh": (
            "#!/bin/sh\n"
            "EIGS=eigenscript-g\n"
            "export EIGENSCRIPT_BIN=eigenscript-h\n"
            '"${EIGS:-eigenscript-i}" work.eigs\n'
        )}, {"eigenscript-g", "eigenscript-h", "eigenscript-i"}),
        ("shell-comment-and-heredoc", {"run.sh": (
            "#!/bin/sh\n"
            "# eigenscript-comment x\n"
            "echo hi   # eigenscript-trailing x\n"
            "cat <<EOF\n"
            "eigenscript-heredoc x\n"
            "EOF\n"
            "eigenscript-real x\n"
        )}, {"eigenscript-real"}),
        ("shell-path-is-not-a-name", {"run.sh":
            "#!/bin/sh\n./eigenscript-local x\n/usr/bin/eigenscript-abs x\n"},
         set()),
        # ROUND 8, finding 4 (measured on 21daf05): a here-string was read
        # as a heredoc opener with delimiter `hello`, so every line after it
        # was swallowed as a heredoc BODY and the file derived nothing.
        ("here-string-is-not-a-heredoc", {"run.sh": (
            "#!/bin/sh\n"
            "tr a-z A-Z <<< hello\n"
            "eigenscript-hs work.eigs\n"
        )}, {"eigenscript-hs"}),
        # Same finding, second shape: `<<WORD` inside a quoted string.
        ("quoted-heredoc-marker-is-text", {"run.sh": (
            "#!/bin/sh\n"
            'echo "see <<EOF above"\n'
            "eigenscript-qh work.eigs\n"
        )}, {"eigenscript-qh"}),
        # ROUND 8, finding 5 (measured): the quoted `$(command -v ...)`
        # idiom, a quoted substitution in an argument, and a `for` list of
        # literal names all derived [] while their unquoted spellings did not.
        ("quoted-command-substitution", {"run.sh": (
            "#!/bin/sh\n"
            'BIN="$(command -v eigenscript-qs)"\n'
            'echo "$(eigenscript-qt --version)"\n'
            'REF="`command -v eigenscript-qb`"\n'
        )}, {"eigenscript-qs", "eigenscript-qt", "eigenscript-qb"}),
        # ROUND 9 (critic r8 ledger 4): `$(...)` inside double quotes is
        # SHELL, so the `<<EOF` in it opens a heredoc whose body is data.
        # Round 8 derived `eigenscript-indoc` from the body line.
        ("quoted-subst-heredoc-body-is-data", {"run.sh": (
            "#!/bin/sh\n"
            'msg="$(cat <<EOF\n'
            "eigenscript-indoc --help\n"
            "EOF\n"
            ')"\n'
            "eigenscript-afterdoc work.eigs\n"
        )}, {"eigenscript-afterdoc"}),
        ("for-list-of-names", {"run.sh": (
            "#!/bin/sh\n"
            'for b in eigenscript-fl1 eigenscript-fl2; do "$b" x; done\n'
        )}, {"eigenscript-fl1", "eigenscript-fl2"}),
        ("case-pattern-own-line", {"run.sh": (
            '#!/bin/bash\ncase "$1" in\n'
            '  eigenscript-doc) echo doc ;;\n'
            '  *) : ;;\nesac\n'
        )}, {"eigenscript-doc"}),
        ("case-pattern-one-line", {"run.sh": (
            '#!/bin/bash\ncase "$1" in eigenscript-doc) echo doc ;; *) : ;; esac\n'
        )}, {"eigenscript-doc"}),
        ("case-pattern-dispatch", {"run.sh": (
            '#!/bin/bash\ncase "$1" in\n'
            '  eigenscript-doc) "$1" x ;;\n'
            '  *) : ;;\nesac\n'
        )}, {"eigenscript-doc"}),
        ("extensionless-shebang", {"acceptance":
            "#!/usr/bin/env bash\neigenscript-ext work.eigs\n"},
         {"eigenscript-ext"}),
        ("makefile-recipe", {"Makefile":
            "run: dep\n\t@eigenscript-mk work.eigs\nVAR = eigenscript-var\n"
            "# eigenscript-mkcomment\n"},
         {"eigenscript-mk", "eigenscript-var"}),
        ("python-subprocess", {"run.py": (
            "import subprocess, os, shutil\n"
            "subprocess.run(['eigenscript-p1', 'x'])\n"
            "os.system('eigenscript-p2 x')\n"
            "shutil.which('eigenscript-p3')\n"
            "os.execvp('eigenscript-p4', ['eigenscript-p4'])\n"
            "E = os.environ.get('EIGS', 'eigenscript-p5')\n"
            "# eigenscript-pcomment\n"
            "DOC = 'see eigenscript-pdoc for details'\n"
        )}, {"eigenscript-p1", "eigenscript-p2", "eigenscript-p3",
             "eigenscript-p4", "eigenscript-p5"}),
        ("eigs-exec-family", {"run.eigs": (
            "let r is exec_capture of [\"eigenscript-e1\", \"x\"]\n"
            "let t is exec_capture of [[\"eigenscript-e3\", \"x\"], 5]\n"
            "# eigenscript-ecomment\n"
            "let s is \"eigenscript-estring\"\n"
        )}, {"eigenscript-e1", "eigenscript-e3"}),
        ("yaml-runcmd-only", {".github/workflows/ci.yml": (
            "name: eigenscript-wfname\n"
            "jobs:\n"
            "  t:\n"
            "    steps:\n"
            "      - uses: devcontainers/ci@v0\n"
            "        with:\n"
            "          runCmd: |\n"
            "            eigenscript-y1 work.eigs\n"
            "          push: never\n"
            "          image: ghcr.io/x/eigenscript-image\n"
        )}, {"eigenscript-y1"}),
        ("yaml-every-runcmd", {".github/workflows/ci.yml": (
            "jobs:\n"
            "  first:\n"
            "    steps:\n"
            "      - with:\n"
            "          runCmd: eigenscript work.eigs\n"
            "  second:\n"
            "    steps:\n"
            "      - with:\n"
            "          runCmd: eigenscript-custom work.eigs\n"
        )}, {"eigenscript", "eigenscript-custom"}),
        # --- PATH EDITS (round 5, Fable r4 check 3). The name set is empty
        # for most of these on purpose: a PATH edit is a finding of its own.
        ("path-edit-absolute", {"run.sh":
            "#!/bin/sh\nexport PATH=/opt/foo/bin:$PATH\neigenscript x\n"},
         {"eigenscript"}, {"/opt/foo/bin"}),
        ("path-edit-forms", {"run.sh": (
            "#!/bin/bash\n"
            "PATH=/a/one:$PATH\n"
            "export PATH=\"/a/two:$PATH\"\n"
            "PATH+=:/a/three\n"
            "PATH=$PATH:/a/four\n"
            "echo \"/a/five\" >> $GITHUB_PATH\n"
            "echo /a/six >> \"$GITHUB_PATH\"\n"
        )}, set(), {"/a/one", "/a/two", "/a/three", "/a/four", "/a/five",
                    "/a/six"}),
        ("path-edit-relative-and-home", {"run.sh": (
            "#!/bin/sh\n"
            "export PATH=\"$HOME/.local/bin:$PATH\"\n"
            "export PATH=bin:$PATH\n"
            "export PATH=\"$(cat dir.txt):$PATH\"\n"
        )}, set(), {"$HOME/.local/bin", "bin", "$(cat dir.txt)"}),
        # ROUND 6: a comment and a heredoc BODY are now SCANNED. The
        # heredoc half is the fix (Fable r5 `bash <<EOF` shape); the
        # comment half is the stated PRICE.
        ("path-edit-comment-and-heredoc", {"run.sh": (
            "#!/bin/sh\n"
            "# export PATH=/a/commented:$PATH\n"
            "cat <<EOF\n"
            "export PATH=/a/heredoc:$PATH\n"
            "EOF\n"
            "export PATH=/a/real:$PATH\n"
        )}, set(), {"/a/commented", "/a/heredoc", "/a/real"}),
        # --- ROUND 6: one row per shape Fable r5 walked through (six), the
        # two controls, and the over-broad control that documents the price.
        ("path-edit-env-prefix", {"run.sh":
            "#!/bin/sh\nenv PATH=/a/envpfx:$PATH eigenscript work.eigs\n"},
         {"eigenscript"}, {"/a/envpfx"}),
        ("path-edit-exec-env-prefix", {"run.sh":
            "#!/bin/sh\nexec env PATH=/a/execpfx:$PATH eigenscript work.eigs\n"},
         {"eigenscript"}, {"/a/execpfx"}),
        ("path-edit-bash-c-string", {"run.sh":
            "#!/bin/sh\nbash -c 'PATH=/a/bashc:$PATH eigenscript work.eigs'\n"},
         set(), {"/a/bashc"}),
        ("path-edit-heredoc-body-fed-to-shell", {"run.sh": (
            "#!/bin/sh\n"
            "bash <<EOF\n"
            "export PATH=/a/hdbody:$PATH\n"
            "eigenscript work.eigs\n"
            "EOF\n"
        )}, set(), {"/a/hdbody"}),
        # `~user` is reported RAW: only the harness can resolve it (getent
        # passwd), and only the harness knows the row's scratch $HOME.
        ("path-edit-tilde-user", {"run.sh":
            "#!/bin/sh\nexport PATH=~jon/.local/bin:$PATH\n"},
         set(), {"~jon/.local/bin"}),
        ("path-edit-makefile-top-level-export", {"Makefile":
            "export PATH := /a/toplevel:$(PATH)\nstale:\n\teigenscript x\n"},
         {"eigenscript"}, {"/a/toplevel"}),
        ("path-edit-eigs-string-literal", {"run.eigs":
            "let r is exec_capture of [\"sh\", \"-c\", "
            "\"export PATH=/a/eigslit:$PATH; eigenscript x\"]\n"},
         set(), {"/a/eigslit"}),
        # CONTROLS: both are computed or $HOME-rooted, so neither is a
        # literal absolute directory and neither can refuse a row.
        ("path-edit-controls-pwd-and-home", {"run.sh": (
            "#!/bin/sh\n"
            "export PATH=\"$PWD/bin:$PATH\"\n"
            "export PATH=\"$HOME/.local/bin:$PATH\"\n"
        )}, set(), {"$PWD/bin", "$HOME/.local/bin"}),
        # THE PRICE, as a row: a COMMENT that merely names a PATH edit is
        # extracted, and its consumer's row will FAIL by name. Over-broad
        # in the safe direction, documented rather than hidden.
        ("path-edit-comment-is-over-broad", {"notes.sh":
            "#!/bin/sh\n# to use the system build: export PATH=/usr/bin:$PATH\n"
            "true\n"},
         set(), {"/usr/bin"}),
        ("path-edit-yaml-runcmd-only", {".github/workflows/ci.yml": (
            "jobs:\n"
            "  t:\n"
            "    steps:\n"
            "      - run: echo \"/a/github-path\" >> $GITHUB_PATH\n"
            "      - uses: devcontainers/ci@v0\n"
            "        with:\n"
            "          runCmd: |\n"
            "            export PATH=/a/runcmd:$PATH\n"
            "            eigenscript x\n"
        )}, {"eigenscript"}, {"/a/runcmd"}),
        # ROUND 6: `OTHER = PATH=/a/notrecipe` is now extracted too -- a
        # make variable holding a PATH edit is one `$(OTHER)` away from
        # being a recipe's PATH. The price, in the safe direction.
        ("path-edit-makefile-recipe", {"Makefile":
            "run:\n\texport PATH=/a/recipe:$$PATH; eigenscript x\n"
            "OTHER = PATH=/a/notrecipe\n"},
         {"eigenscript"}, {"/a/recipe", "/a/notrecipe"}),
    ]
    examined = 0
    failed = 0
    tmp = tempfile.mkdtemp(prefix="ca-dv-")
    try:
        for case in cases:
            name, files, want = case[0], case[1], case[2]
            want_edits = case[3] if len(case) > 3 else set()
            examined += 1
            root = os.path.join(tmp, name)
            for rel, content in files.items():
                dest = os.path.join(root, rel)
                os.makedirs(os.path.dirname(dest), exist_ok=True)
                with open(dest, "w") as fh:
                    fh.write(content)
            variants, excluded, nfiles, noccur, edits, pfiles, nedits = derive(root)
            got = set(n for n, _, _ in variants)
            if got != want:
                sys.stderr.write(
                    "FAIL %s: got %r want %r\n" % (name, sorted(got), sorted(want))
                )
                failed += 1
            got_edits = set(c for c, _, _ in edits)
            if got_edits != want_edits:
                sys.stderr.write(
                    "FAIL %s: pathedit got %r want %r\n"
                    % (name, sorted(got_edits), sorted(want_edits))
                )
                failed += 1
            if want_edits and pfiles == 0:
                sys.stderr.write("FAIL %s: PATH scan examined ZERO files\n" % name)
                failed += 1
            if name.startswith("path-edit"):
                continue
            if nfiles == 0:
                sys.stderr.write("FAIL %s: examined ZERO files\n" % name)
                failed += 1
            if noccur == 0:
                sys.stderr.write("FAIL %s: examined ZERO occurrences\n" % name)
                failed += 1
            # every occurrence is either a variant or reported as excluded
            exnames = set(n for n, _, _ in excluded)
            if name == "real-shapes-are-not-invocations" and len(exnames) != 8:
                sys.stderr.write(
                    "FAIL %s: excluded=%r want 8 names\n" % (name, sorted(exnames))
                )
                failed += 1
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    if examined != len(cases) or examined == 0:
        sys.stderr.write(
            "FAIL examined=%d len(cases)=%d (want examined == len(table) > 0)\n"
            % (examined, len(cases))
        )
        return 1
    if failed:
        sys.stderr.write("SELFTEST: FAIL %d/%d\n" % (failed, examined))
        return 1
    sys.stdout.write("SELFTEST: PASS examined=%d\n" % examined)
    return 0


def main(argv):
    if len(argv) == 2 and argv[1] == "--selftest":
        return selftest()
    if len(argv) == 3 and argv[1] == "--shell":
        # A DECLARED acceptance command is shell text with no file of its
        # own. It goes through the same call-site rule as everything else,
        # so a declared fallback cannot smuggle a name in from a comment.
        hits = []
        edits = []
        try:
            text = open(argv[2]).read()
        except OSError:
            return 1
        base = os.path.basename(argv[2])
        scan_shell(text, hits, base, whole_file=True)
        scan_path_edits(text, edits, base)
        seen = set()
        out = []
        for name, path, line in hits:
            if name in seen:
                continue
            seen.add(name)
            out.append("variant|%s|%s:%d" % (name, path, line))
        pseen = set()
        for comp, path, line in edits:
            if comp in pseen:
                continue
            pseen.add(comp)
            out.append("pathedit|%s|%s:%d" % (comp, path, line))
        out.append("examined|1|%d" % len(hits))
        out.append("pathexamined|1|%d" % len(edits))
        sys.stdout.write("\n".join(out) + "\n")
        return 0
    if len(argv) != 2:
        sys.stderr.write("usage: %s DIR | --selftest\n" % argv[0])
        return 2
    root = argv[1]
    if not os.path.isdir(root):
        return 1
    variants, excluded, files, occurrences, edits, pfiles, nedits = derive(root)
    out = []
    for name, path, line in variants:
        out.append("variant|%s|%s:%d" % (name, path, line))
    for name, path, line in excluded:
        out.append("excluded|%s|%s:%d" % (name, path, line))
    for comp, path, line in edits:
        out.append("pathedit|%s|%s:%d" % (comp, path, line))
    out.append("examined|%d|%d" % (files, occurrences))
    out.append("pathexamined|%d|%d" % (pfiles, nedits))
    sys.stdout.write("\n".join(out) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
