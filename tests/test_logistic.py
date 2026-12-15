"""Compare the executed example to an independent derivative-based key."""
import json
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / "tools"))
from logistic_oracle import reference


def run(*args):
    return subprocess.check_output([sys.argv[1], *args], text=True, timeout=30)


example = root / "examples" / "logistic.eigs"
assert json.loads(run("--lint", "--json", example)) == []
rows = [json.loads(line) for line in run(example).splitlines()]
assert len(rows) == 105
assert rows[:4] == [[2.8, 35, True, False], [2.9, 61, True, False],
                    [2.95, 111, True, False], [2.99, 462, True, False]]
for (i, exponent, expected), (rate, report, chaotic) in zip(reference(), rows[4:]):
    assert rate == i / 100
    if expected is not None:
        assert chaotic is expected, (rate, exponent, chaotic)
    if i == 390:
        assert report == "oscillating"

# Check the bare alias before another assignment can repoint it.
assert run("-e", """x is 0.2
for i in range of 15:
    x is 3.9 * x * (1 - x)
print of chaotic
for i in range of 985:
    x is 3.9 * x * (1 - x)
print of chaotic
x is "text"
print of (chaotic of x)
""").splitlines() == ["false", "true", "false"]
