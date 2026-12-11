"""Locate the command in the literal argv of the launchers our shell gates read.

This describes option arity, not a CLI validator. Short options may be
clustered, and a required value can be attached or in the following word.
Optional GNU option values must be attached. Expansion and shell syntax
belong to the calling shell reader. An env -S string is a separate command
language and is left unread. Unknown options are treated as flags: an
operand-taking option outside this table can hide a command.
"""
from typing import NamedTuple


class Options(NamedTuple):
    short_values: str = ""
    long_values: tuple = ()
    short_stop: str = ""
    long_stop: tuple = ("--help", "--version")
    short_optional: str = ""


WRAPPERS = {
    "builtin": Options(),
    "command": Options(short_stop="vV"),
    "env": Options("uCa", ("--unset", "--chdir", "--argv0"), short_stop="S",
                   long_stop=("--help", "--version", "--split-string")),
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
                                 "--max-chars", "--max-lines", "--max-procs",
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
        self.needs_value = False
        self.no_command = False
        self.duration = name == "timeout"
        self.include_lookup = include_lookup

    def consume(self, word):
        if self.no_command:
            return True
        if self.needs_value:
            self.needs_value = False
            return True
        if self.options and word == "--":
            self.options = False
            return True
        if self.options and word.startswith("--"):
            name, equals, _ = word.partition("=")
            self.no_command = name in self.spec.long_stop
            self.needs_value = name in self.spec.long_values and not equals
            return True
        if self.options and word.startswith("-") and word != "-":
            for i, flag in enumerate(word[1:], 1):
                if flag in self.spec.short_stop:
                    if self.name != "command" or not self.include_lookup:
                        self.no_command = True
                    break
                if flag in self.spec.short_values:
                    self.needs_value = i == len(word) - 1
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
            self.duration = self.options = False
            return True
        return False
