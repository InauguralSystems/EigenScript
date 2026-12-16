"""Inspect the compiled unit, including nested chunks, and its actual calls."""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile


def run(source, **settings):
    path.write_text(source)
    env = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
    env.update(EIGS_DUMP_BC="1", EIGS_OBS_GATE_STATS="1", **settings)
    p = subprocess.run([sys.argv[1], path], env=env, text=True,
                       capture_output=True, check=True, timeout=15)
    return p.stdout.strip(), p.stderr


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "bindings.eigs"
    answer, listing = run("""x is 1
define f as:
    y is 2
    return y
z is f of null
print of z
""")
    assert answer == "2" and "OBSERVE_" not in listing, listing

    mixed = """x is 1
x is 2
w is 5
w is 6
print of (what is x)
"""
    tape = Path(tmp) / "mixed.tape"
    answer, listing = run(mixed, EIGS_TRACE=str(tape))
    ops = re.findall(r"\[L(\d+)\] (OBSERVE_\w+)\s+(\d+)", listing)
    assert ops == [(line, op, "0") for line in ("1", "2")
                   for op in ("OBSERVE_ASSIGN", "OBSERVE_NAME_POST")], listing
    assert answer == "2" and "obs-gate: observe-calls 2" in listing, listing
    selective = tape.read_bytes()
    _, forced = run(mixed, EIGS_TRACE=str(tape), EIGS_OBS_FORCE="1")
    assert "obs-gate: observe-calls 4" in forced, forced
    # Independent processes draw different dictionary keys.
    header = rb"^(V [0-9]+ [^ \n]+ )[0-9a-f]{32}\n"
    assert selective and re.sub(header, rb"\1\n", tape.read_bytes()) == re.sub(header, rb"\1\n", selective)

    answer, listing = run("""define settle as:
    x is 1.0
    loop while not converged:
        x is x / 2
    print of converged
    scratch is 1
    print of converged
    return converged of x
print of (settle of null)
""")
    assert answer.splitlines() == ["true", "false", "true"], (answer, listing)
