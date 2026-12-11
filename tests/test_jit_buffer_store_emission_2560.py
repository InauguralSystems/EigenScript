#!/usr/bin/env python3
"""Check each #2528 float-index store against its finalized thunk's bytecode range.

A handback at INDEX_SET within that range can still run the store in the VM.
The compiled-range diagnostic cannot detect that kind of early exit.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
from tempfile import TemporaryDirectory

from buffer_store_programs import OSR, hot_store, loop_store
from sanitizer_diagnostic import hard_diagnostic


def store_offsets(function, diagnostics):
    # Disassemble just the named function. The program's module and any
    # other functions have their own bytecode offsets starting at zero.
    listing = re.search(rf"^=== <module>\.fn\[\d+\] \({function}, [^\n]*\n"
                        r"((?:\d+ \[L\d+\] [^\n]*\n)+)", diagnostics, re.M)
    if not listing:
        return []
    return [int(pc) for pc in re.findall(r"^(\d+) \[L\d+\] INDEX_SET\b",
                                         listing.group(1), re.M)]


def main():
    eigs = Path(sys.argv[1]).resolve()
    env = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
    env.update(EIGS_DUMP_BC="1", EIGS_JIT_DEBUG="1")
    expected = '["value", "buffer store: expected a finite number"]\n[7.5, 6.0]\n'
    failures = 0
    with TemporaryDirectory() as tmp:
        program = Path(tmp) / "store.eigs"
        for function, fixture, extra in (("put", hot_store, {}), ("fill", loop_store, OSR)):
            for index in ("0.0", "-2.0"):
                program.write_text(fixture(index, "1e999"))
                child = subprocess.run([eigs, program], env={**env, **extra},
                                       capture_output=True, text=True)
                stores = store_offsets(function, child.stderr)
                compiled = re.findall(rf"^\[jit\] compiled {function}: entry=(\d+) prefix=(\d+) bytes ",
                                      child.stderr, re.M)
                # put enters on a call; fill enters the loop through OSR.
                ranges = [(int(start), int(end)) for start, end in compiled
                          if (int(start) > 0) == (function == "fill")]
                covered = len(stores) == 1 and any(start <= stores[0] < end for start, end in ranges)
                ok = child.returncode == 0 and child.stdout == expected and covered
                if hard_diagnostic(child.stderr):
                    ok = False
                print(f"{'PASS' if ok else 'FAIL'}: {function}[{index}] "
                      f"INDEX_SET={stores} compiled ranges={ranges}")
                if not ok:
                    failures += 1
                    print(f"exit={child.returncode} stdout={child.stdout!r}\n{child.stderr}")
    return bool(failures)


if __name__ == "__main__":
    sys.exit(main())
