"""An uncaught main throw must not start a cooperative worker."""
import os
from pathlib import Path
import subprocess
import tempfile

from sanitizer_diagnostic import hard_diagnostic


def check(binary, root, worker, tier):
    script = root / "main.eigs"
    marker = root / "worker.txt"
    script.write_text("define w() as:\n" + worker +
                      "\n    return 1\nt is task_spawn of w\nthrow of {\"code\": 7}\n")
    tape = root / "main.trace"
    for mode in ("live", "record", "replay"):
        env = os.environ.copy()
        for key in ("EIGS_JIT_OFF", "EIGS_TRACE", "EIGS_REPLAY"):
            env.pop(key, None)
        env.update(tier)
        if mode == "record":
            if tape.exists():
                tape.unlink()
            env["EIGS_TRACE"] = str(tape)
        elif mode == "replay":
            if not tape.stat().st_size:
                raise SystemExit("empty main error recording")
            env.update(EIGS_REPLAY=str(tape), EIGS_REPLAY_STRICT="1")
        run = subprocess.run([binary, script], cwd=root, env=env, timeout=1,
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        if (hard_diagnostic(run.stdout) or run.returncode != 1 or
                "code" not in run.stdout or
                "WORKER_RAN" in run.stdout or marker.exists()):
            raise SystemExit(f"{tier} {mode} rc={run.returncode}: {run.stdout}")


with tempfile.TemporaryDirectory() as directory:
    for settings in ({"EIGS_JIT_OFF": "1"}, {"EIGS_JIT_ENTRY_THRESHOLD": "1"}):
        for body in ("    loop while true:\n        task_yield of null",
                     '    print of "WORKER_RAN"\n    write_text of ["worker.txt", "ran"]'):
            check(Path("./eigenscript").resolve(), Path(directory), body, settings)
