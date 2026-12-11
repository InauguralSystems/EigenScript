"""Locate the command in the literal argv of the launchers our shell gates read.

This describes option arity, not a CLI validator. Short options may be
clustered, and a required value can be attached or in the following word.
Optional GNU option values must be attached. Expansion and shell syntax
belong to the calling shell reader. An env -S string is a separate command
language. Only empty strings and simple literal assignments are read.
Unknown options are treated as flags, so an operand-taking option outside
this table can hide a command.
"""
import re
from typing import NamedTuple


_DURATION = re.compile(r"\+?(?:(?:\d+(?:\.\d*)?|\.\d+)(?:e[+-]?\d+)?|inf(?:inity)?)[smhd]?",
                       re.IGNORECASE)


class Options(NamedTuple):
    short_values: str = ""
    long_values: tuple = ()
    short_stop: str = ""
    long_stop: tuple = ("--help", "--version")
    short_optional: str = ""


WRAPPERS = {
    "builtin": Options(),
    "command": Options(short_stop="vV"),
    "env": Options("uCaS", ("--unset", "--chdir", "--argv0", "--split-string")),
    "exec": Options("a"),
    "ionice": Options("cn", ("--class", "--classdata"), short_stop="pPuVh",
                      long_stop=("--pid", "--pgid", "--uid", "--help", "--version")),
    "nice": Options("n", ("--adjustment",)),
    "nohup": Options(),
    "setsid": Options(short_stop="hV"),
    "stdbuf": Options("ioe", ("--input", "--output", "--error")),
    "sudo": Options("acCDghpRrTtuU",
                    ("--auth-type", "--chdir", "--chroot", "--close-from",
                     "--command-timeout", "--group", "--host", "--login-class",
                     "--other-user", "--prompt", "--role", "--type", "--user"),
                    "elKvV", ("--edit", "--help", "--list", "--remove-timestamp",
                               "--validate", "--version")),
    "time": Options("fo", ("--format", "--output")),
    "timeout": Options("ks", ("--kill-after", "--signal")),
    "xargs": Options("adEILnPs", ("--arg-file", "--delimiter", "--max-args",
                                 "--max-chars", "--max-procs",
                                 "--process-slot-var"), short_optional="eil"),
    "xvfb-run": Options("efnpsw", ("--error-file", "--auth-file", "--server-num",
                                  "--xauth-protocol", "--server-args", "--wait"),
                        short_stop="h"),
}


class WrapperArguments:
    """Read prefix words until consume() returns False at the command."""

    def __init__(self, name, *, include_lookup=False):
        self.name = name
        self.spec = WRAPPERS[name]
        self.options = True
        self.needs_value = ""
        self.no_command = False
        self.duration = name == "timeout"
        self.possible_duration = False
        self.include_lookup = include_lookup

    def _value(self, flag, value):
        if self.name == "env" and flag in ("S", "--split-string"):
            # A literal prefix of assignments leaves the following command in
            # argv. Anything else can supply the command itself.
            fields = value.split()
            self.no_command = not all(re.fullmatch(r"[A-Za-z_]\w*=[\w./+-]*", field)
                                      for field in fields)
            if fields:
                self.options = False

    def consume(self, word, *, expansion=False):
        if self.no_command:
            return True
        if self.needs_value:
            self._value(self.needs_value, word)
            self.needs_value = ""
            return True
        if self.duration and expansion:
            # An expansion may supply the duration, or vanish before real
            # options and a literal duration. Keep both readings possible.
            self.possible_duration = True
            return True
        if self.options and word == "--":
            self.options = False
            return True
        if self.options and word.startswith("--"):
            name, equals, value = word.partition("=")
            self.no_command = name in self.spec.long_stop
            if name in self.spec.long_values:
                if equals:
                    self._value(name, value)
                else:
                    self.needs_value = name
            return True
        if self.options and word.startswith("-") and word != "-":
            for i, flag in enumerate(word[1:], 1):
                if flag in self.spec.short_stop:
                    if self.name != "command" or not self.include_lookup:
                        self.no_command = True
                    break
                if flag in self.spec.short_values:
                    if i == len(word) - 1:
                        self.needs_value = flag
                    else:
                        self._value(flag, word[i + 1:])
                    break
                if flag in self.spec.short_optional:
                    break
            return True
        if self.name == "env" and self.options and word == "-":
            return True
        if self.name in ("env", "sudo") and "=" in word and word.split("=", 1)[0]:
            self.options = False
            return True
        if self.duration:
            if self.possible_duration:
                # A non-duration here is the command after a variable budget.
                if not _DURATION.fullmatch(word):
                    return False
            self.duration = self.options = False
            return True
        return False
