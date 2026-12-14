"""Optional Linux consistency experiment. Run after make build from the repo root."""
from hashlib import sha256
from itertools import accumulate, product
import json
import os
from pathlib import Path
import subprocess
import tempfile
import shutil

BINARY = Path(__file__).resolve().parents[2] / "src/eigenscript"
LOCAL = ("converged", "stable", "equilibrium", "oscillating", "diverging")
OUTPUTS = LOCAL + ("improving", "report")


def cover(alphabet, order):
    """Concatenate the Lyndon words whose periods divide order, then close."""
    word = [0] * (order + 1)

    def visit(i, period):
        if i > order:
            if order % period == 0:
                yield from (alphabet[j] for j in word[1:period + 1])
            return
        word[i] = word[i - period]
        yield from visit(i + 1, period)
        for j in range(word[i - period] + 1, len(alphabet)):
            word[i] = j
            yield from visit(i + 1, i)

    cycle = list(visit(1, 1))
    return cycle + cycle[:order - 1]


def verify(stream, alphabet, order):
    remaining = set(product(alphabet, repeat=order))
    for i in range(len(stream) - order + 1):
        word = tuple(stream[i:i + order])
        if word not in remaining:
            raise ValueError(f"unexpected or duplicate word {word} at {i}")
        remaining.remove(word)
    if remaining:
        raise ValueError(f"missing word {min(remaining)}")
    if stream[:order - 1] != stream[-(order - 1):]:
        raise ValueError("cover does not wrap")


def program(fresh):
    fields = " ".join("{" + pred + " of x}" for pred in OUTPUTS)
    # A function activation gives x a new observer slot for every replay.
    if fresh:
        return f'''define replay(xs, i) as:
    local x is xs[i - 10]
    local j is i - 9
    loop while j <= i:
        x is xs[j]
        j += 1
    print of f"{fields}"

samples is json_decode of (read_text of "samples.json")
k is 10
loop while k < (len of samples):
    replay of [samples, k]
    k += 1
'''
    return f'''samples is json_decode of (read_text of "samples.json")
k is 0
loop while k < (len of samples):
    x is samples[k]
    if k >= 10:
        print of f"{fields}"
    k += 1
'''


def run(root, mode, env):
    command = [BINARY, mode + ".eigs"]
    # GNU time starts the runtime from a small process, keeping Python's
    # cover set and comparison buffers out of the peak memory measurement.
    timer = shutil.which("time")
    if timer:
        command = [timer, "-f", mode + " %e s %M KiB", *command]
    with (root / mode).open("w") as output:
        subprocess.run(command, cwd=root, env=env, stdout=output, check=True)
    return (root / mode).read_text().splitlines()


def check(root, samples, env, control=False):
    (root / "samples.json").write_text(json.dumps(samples))
    rolling, fresh = (run(root, mode, env) for mode in ("rolling", "fresh"))
    counts = dict.fromkeys(OUTPUTS, 0)
    for i, a, b in zip(range(len(samples)-10), rolling, fresh, strict=True):
        for pred, x, y in zip(OUTPUTS, a.split(), b.split(), strict=True):
            if x != y:
                if pred in LOCAL:
                    raise AssertionError(f"{i} {samples[i:i+11]} {pred}: rolling {x}, fresh {y}")
                counts[pred] += 1
    if control:
        if (rolling[-1].split()[-2:] != ["false", "moving"] or
                fresh[-1].split()[-2:] != ["true", "improving"]):
            raise AssertionError(f"running best/reset: {rolling[-1]} vs {fresh[-1]}")
    print(len(rolling), counts, flush=True)
    return tuple(sha256((root / mode).read_bytes()).digest() for mode in ("rolling", "fresh"))


def main(root):
    for mode in ("rolling", "fresh"):
        path = root / (mode + ".eigs")
        path.write_text(program(mode == "fresh"))
        subprocess.run([BINARY, "--lint", "--json", path], check=True)
    streams = [[0, 1] + [0] * 9 + [1]]
    for alphabet, order in [((0, 1), 11), ((0, 1, 2), 11), ((-1, 1), 10)]:
        stream = cover(alphabet, order)
        verify(stream, alphabet, order)
        try:
            verify(stream[:-1], alphabet, order)
        except ValueError as exc:
            if not str(exc).startswith("missing word"):
                raise
        else:
            raise AssertionError("truncated cover passed")
        streams.append(stream if order == 11 else list(accumulate(stream, initial=0)))
    env = os.environ.copy()
    for key in ("EIGS_JIT_OFF", "EIGS_JIT_OSR_THRESHOLD"):
        env.pop(key, None)
    baseline = {}
    for flags in ({}, {"EIGS_JIT_OFF": "1"}, {"EIGS_JIT_OSR_THRESHOLD": "1"}):
        for i, samples in enumerate(streams):
            print(flags, len(samples), flush=True)
            result = check(root, samples, env | flags, control=i == 0)
            if baseline.setdefault(i, result) != result:
                raise AssertionError(f"output changed under {flags} for stream {i}")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        main(Path(directory))
