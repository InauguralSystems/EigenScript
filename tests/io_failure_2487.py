"""One isolated write, flush or close failure in the store and trace tests."""
import functools
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


@functools.lru_cache(maxsize=1)
def _shim():
    here = Path(__file__).resolve().parent
    flags = (here.parent / "tools/werror_flags.txt").read_text().split()
    if not flags:
        raise RuntimeError("empty tools/werror_flags.txt")
    cc = shlex.split(os.environ.get("CC", "cc"))
    link = ["-dynamiclib"] if sys.platform == "darwin" else ["-shared", "-fPIC", "-ldl"]
    tmp = tempfile.TemporaryDirectory(prefix="io-2487-")
    subprocess.run([*cc, *flags, "-Wall", "-Wextra", "-Werror", str(here / "io_failure_2487.c"),
                    *link, "-o", str(Path(tmp.name) / "io.so")], check=True)
    return tmp


def fail_io(path, call, nth=1):
    preload = "DYLD_INSERT_LIBRARIES" if sys.platform == "darwin" else "LD_PRELOAD"
    lib = str(Path(_shim().name) / "io.so")
    options = os.environ.get("ASAN_OPTIONS", "")
    return {"FAIL_IO_FILE": str(path), "FAIL_IO_CALL": call, "FAIL_IO_NTH": str(nth),
            preload: lib + (":" + os.environ[preload] if os.environ.get(preload) else ""),
            "ASAN_OPTIONS": (options + ":" if options else "") + "verify_asan_link_order=0"}
