"""Host requirements for the gate self-test registry (#2670).

The registry declares only extras. The base includes the tools used to
select, time and run tests, even when a row needs no extras.
"""
import ctypes
import functools
import os
import platform
import shutil
import subprocess
import sys

BASE = ("bash", "POSIX utilities", "coreutils", "timeout or gtimeout",
        "git", "python3", "make", "C toolchain", "built src/eigenscript")

# Honour the same overrides as the scripts that consume these commands.
_COMMANDS = {
    "actionlint": "actionlint",
    "curl": "curl",
    "dash": "dash",
    "flock": "flock",
    "ps": "ps",
    "setsid": "setsid",
    "tar": "tar",
    "timeout": "timeout",  # rows that call timeout by name, without gtimeout fallback
    "valgrind": os.environ.get("VALGRIND", "valgrind"),
}
_LIBRARIES = {
    "sdl2": ("libSDL2-2.0.so.0", "libSDL2.so"),
}


def _runs(*args, prefix=b""):
    try:
        result = subprocess.run(args, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.DEVNULL, timeout=10)
    except (OSError, subprocess.TimeoutExpired):
        return False
    return result.returncode == 0 and result.stdout.startswith(prefix)


def _loadable(names):
    for name in names:
        try:
            ctypes.CDLL(name)
        except OSError:
            continue
        return True
    return False


# The driver runs with -I, the rows that import yaml do not. Probe the
# interpreter with the row's import path, without importing into the driver.
_PROBES = {
    # CI places tools/cc-guard-bin first on PATH. A guard without a real
    # compiler cannot satisfy a requirement. --version exercises the handoff.
    "clang": lambda: _runs(os.environ.get("CLANG", "clang"), "--version"),
    "gcc": lambda: _runs("gcc", "--version"),
    "pyyaml": lambda: _runs("python3", "-c", "import yaml"),
    "perl-hires": lambda: _runs("perl", "-MTime::HiRes=time", "-e", "time"),
    "make381": lambda: _runs(os.environ.get("MAKE381", "/usr/local/bin/make-3.81"),
                              "--version", prefix=b"GNU Make 3.81\n"),
    "make4": lambda: _runs("make", "--version", prefix=b"GNU Make 4."),
    "linux": lambda: sys.platform == "linux",
    "x86_64": lambda: platform.machine() == "x86_64",
    "symbols": lambda: bool(shutil.which("readelf") or shutil.which("nm")),
}
REQUIREMENTS = frozenset(_COMMANDS) | frozenset(_LIBRARIES) | frozenset(_PROBES)


@functools.lru_cache(maxsize=None)
def available(name):
    """Probe each distinct requirement at most once per driver invocation."""
    if name in _COMMANDS:
        return shutil.which(_COMMANDS[name]) is not None
    if name in _LIBRARIES:
        return _loadable(_LIBRARIES[name])
    return _PROBES[name]()
