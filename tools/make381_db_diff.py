"""Read the variable tables in GNU Make's -p output and compare their values.

Only include variables whose origin names a source file. Parse the other
origins too: silently dropping an unrecognised record could hide the only
difference between two versions of make.
"""
import re
from dataclasses import dataclass, field
from itertools import zip_longest


ORIGIN = re.compile(
    r"# (default|environment(?: under -e)?|automatic|command line|makefile|"
    r"[`']override' directive)(?: private)?(?: \(from [`'](.+)', line ([0-9]+)\))?"
)
ASSIGNMENT = re.compile(r"(.+?) (:=|\+=|=) (.*)")
FLAVOUR = {"=": "recursive", ":=": "simple", "+=": "append"}
STATS = "# variable set hash-table stats:"


@dataclass(frozen=True)
class Variable:
    file: str
    line: int
    flavour: str
    value: str


@dataclass
class Database:
    # The key also contains the scope and target: an assignment to %.o: CFLAGS
    # is distinct from one to foo.o: CFLAGS or to the global CFLAGS.
    variables: dict = field(default_factory=dict)
    entries: int = 0

    @property
    def variable_count(self):
        return sum(len(records) for records in self.variables.values())

    def record(self, origin, scope, target, name, flavour, value):
        self.entries += 1
        kind, filename, number = origin.groups()
        if not filename or kind in ("default", "automatic", "environment",
                                    "environment under -e", "command line"):
            return
        if name == "MAKEFILE_LIST":
            return
        key = (scope, target, name)
        # Make prints a separate record for each pattern-specific append.
        self.variables.setdefault(key, []).append(Variable(filename, int(number), flavour, value))


def unknown(line):
    return ValueError(f"unrecognised make database text: {line!r}")


def assignment(lines, i, text):
    """Consume an assignment, including embedded newlines inside a define."""
    match = ASSIGNMENT.fullmatch(text)
    if match:
        name, op, value = match.groups()
        return i + 1, name, FLAVOUR[op], value
    if not text.startswith("define ") or not text[7:]:
        raise unknown(text)
    start = i + 1
    end = None
    for index in range(start, len(lines)):
        line = lines[index]
        if ORIGIN.fullmatch(line) or line == STATS:
            break
        if line == "endef":
            # A nested definition may put its own endef (and blank lines)
            # inside the value. Keep the last endef before the next origin.
            end = index
    if end is None:
        raise ValueError(f"unterminated database record {text!r} near {lines[i:i + 4]!r}")
    return end + 1, text[7:], "recursive", "\n".join(lines[start:end])


def simple_value(lines, i, value, *, pattern=False, owner=None):
    """A := value can span lines, without the define/endef delimiters."""
    start = i
    while i < len(lines):
        line = lines[i]
        if ORIGIN.fullmatch(line) or line == STATS:
            break
        if line.startswith("# ") and " (from " in line:
            raise unknown(line)
        if owner and line == "# Not a target:":
            break
        if pattern and lines[i] == "" and i + 1 < len(lines):
            if (lines[i + 1].endswith(" :") or
                    re.fullmatch(r"# [0-9]+ pattern-specific variable values", lines[i + 1])):
                break  # blank separating pattern entries or their summary
        if owner and i + 1 < len(lines) and lines[i + 1].startswith("#  "):
            if re.match(re.escape(owner) + r"::?(?: |$)", lines[i]):
                break  # 4.x prints its target header after the last assignment
        i += 1
    return i, "\n".join([value] + lines[start:i])


def parse_globals(lines, db):
    i = 0
    while i < len(lines) and not lines[i]:
        i += 1
    while i < len(lines) and lines[i] != STATS:
        origin = ORIGIN.fullmatch(lines[i])
        if not origin or i + 1 >= len(lines):
            raise unknown(lines[i])
        i, name, flavour, value = assignment(lines, i + 1, lines[i + 1])
        # A simple (immediately expanded) multiline value is printed verbatim.
        if flavour == "simple":
            i, value = simple_value(lines, i, value)
        db.record(origin, "global", "", name, flavour, value)
    if i + 1 >= len(lines) or lines[i] != STATS:
        raise ValueError("missing global variable table statistics")
    load = re.fullmatch(r"# Load=(\d+)/.*", lines[i + 1])
    if not load or int(load[1]) != db.entries or any(lines[i + 2:]):
        raise unknown("\n".join(lines[i:]))


def parse_patterns(lines, db):
    i = 0
    count = 0
    while i < len(lines):
        line = lines[i]
        i += 1
        if not line:
            continue
        if line.endswith(" :") and i + 1 < len(lines):
            target = line[:-2]
            origin = ORIGIN.fullmatch(lines[i])
            if not origin or not lines[i + 1].startswith("# "):
                raise unknown("\n".join(lines[i:i + 2]))
            i, name, flavour, value = assignment(lines, i + 1, lines[i + 1][2:])
            if flavour == "simple":
                i, value = simple_value(lines, i, value, pattern=True)
            db.record(origin, "pattern", target, name, flavour, value)
            count += 1
            continue
        expected = (f"# {count} pattern-specific variable values" if count
                    else "# No pattern-specific variable values.")
        if line != expected or any(lines[i:]):
            raise unknown(line)
        return
    raise ValueError("missing pattern variable table summary")


def parse_files(lines, db):
    table_start = db.entries
    target = ""
    i = 0
    while i < len(lines):
        line = lines[i]
        i += 1
        origin = ORIGIN.fullmatch(line)
        if origin:
            if i == len(lines):
                raise unknown(line)
            text = lines[i]
            commented = text.startswith("# ")  # 3.81, and automatic values in 4.x
            if commented:
                owner, text = target, text[2:]
            else:  # 4.x prints "target: NAME = value" before the target itself
                owner, sep, text = text.partition(": ")
                if not sep:
                    raise unknown(lines[i])
            if not owner:
                raise unknown(line)
            i, name, flavour, value = assignment(lines, i, text)
            if flavour == "simple":
                i, value = simple_value(lines, i, value, owner=None if commented else owner)
            db.record(origin, "target", owner, name, flavour, value)
        elif not line:
            target = ""
        elif line == STATS:
            load = re.fullmatch(r"# Load=(\d+)/.*", lines[i]) if i < len(lines) else None
            if not load or int(load[1]) != db.entries - table_start:
                raise unknown("\n".join(lines[i - 1:i + 1]))
            table_start = db.entries
            i += 1
        elif line.startswith(("\t", "#  ")) or line == "# Not a target:":
            continue  # recipes and target status
        elif line.startswith("# ") or ":" not in line:
            raise unknown(line)
        else:
            target = re.split(r"::?(?: |$)", line, maxsplit=1)[0]
    if table_start != db.entries:
        raise ValueError("missing target variable table statistics")


def parse_database(output):
    lines = output.split("\n")  # splitlines() also splits literal CR and VT in values
    markers = ["# Variables", "# Pattern-specific Variable Values", "# Directories",
               "# Files", "# files hash-table stats:"]
    offsets = []
    start = 0
    for marker in markers:
        try:
            offset = lines.index(marker, start)
        except ValueError:
            raise ValueError(f"missing make database section {marker!r}") from None
        offsets.append(offset)
        start = offset + 1
    if not any(line.startswith("# Finished Make data base on ") for line in lines[start:]):
        raise ValueError("incomplete make database")
    variables, patterns, directories, files, end = offsets
    db = Database()
    parse_globals(lines[variables + 1:patterns], db)
    parse_patterns(lines[patterns + 1:directories], db)
    parse_files(lines[files + 1:end], db)
    return db


def differences(old, current):
    reports = []
    for key in sorted(old.variables.keys() | current.variables.keys()):
        scope, target, name = key
        label = name if scope == "global" else f"{target}: {name}"
        before = old.variables.get(key, [])
        after = current.variables.get(key, [])
        for a, b in zip_longest(before, after):
            if a and b and (a.flavour, a.value) == (b.flavour, b.value):
                continue
            ref = b or a
            left = f"{a.flavour} {a.value!r}" if a else "<absent>"
            right = f"{b.flavour} {b.value!r}" if b else "<absent>"
            line = f"{ref.file}:{ref.line}: {label}: 3.81 {left} | current {right}"
            if a and b and (a.file, a.line) != (b.file, b.line):
                source = "line " if a.file == b.file else a.file + ":"
                line += f" (3.81 {source}{a.line})"
            reports.append(line)
    return reports
