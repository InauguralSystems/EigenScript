"""Run once from a clean phase2-r3-final worktree with the experiment refs fetched."""
import hashlib
import json
from pathlib import Path
import subprocess
import sys

R3 = "5b93b236720c202f62d950e25ec9b888091cd809"
REVEAL = "bccdb64a4c1b2562bfc9b5cf1aa8499dbaa05afc"
ARMS = {
    "INC": "3d8a14b49e88a59a37e1d3501891afe2d430ffcb",
    "R3": R3,
    "O1": "0dbfc48c2ab91c893de7da990a98ac2bb3442bec",
    "O2": "108f9a4cd6fc0b1708c41c578d56ba89376511bc",
    "INT": "4a7242105b45ffb5e38266fcc1c20cbbf03322e8",
}


def tagged(name):
    return subprocess.check_output(["git", "show", f"{REVEAL}:reveal-r3/result/H1/{name}"])


def capture(out):
    if subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip() != R3:
        raise SystemExit("use the R3 worktree")
    tools = Path("tools/observer_oracle").resolve()

    out.mkdir()
    original = json.loads(tagged("manifest.json"))
    # The reveal included its own plants.py in the measurement graph.
    # Load the entire tagged graph and keep the R3 build recipe separate.
    archive = subprocess.check_output(["git", "archive", f"{REVEAL}:reveal-r3/result/instrument", "tools"])
    subprocess.run(["tar", "-x", "-C", out], input=archive, check=True)
    sys.path.insert(0, str(out / "tools/observer_oracle"))
    import judge

    for name in judge.F.SET:
        data = tagged(name)
        if hashlib.sha256(data).hexdigest() != original["set"][name]:
            raise ValueError(name)
        (out / name).write_bytes(data)
    binaries = {}
    for arm, sha in ARMS.items():
        stamp = json.loads(subprocess.check_output(["bash", tools / "build_arm.sh", sha]))
        if stamp["source_sha"] != sha or stamp["recipe_id"] != original["arms"]["R3"]["recipe_id"]:
            raise ValueError(arm)
        binaries[arm] = stamp["binary"]
    corpus, _ = judge.load(out)
    manifest = judge.F.write_manifest(out, binaries)
    for key in ("set", "code", "programs"):
        if manifest[key] != original[key]:
            raise ValueError(f"changed {key}")
    judge.F.verify_manifest(out, binaries)
    rows = {row["id"]: row for row in corpus["rows"]}
    got, split, skipped, order, _ = judge.run_arms(binaries, rows, 1758)
    if split or skipped != {("INC", "f14_7", "int64")}:
        raise ValueError((split, skipped))
    raw = out / "readings.tsv"
    with raw.open("x") as f:
        print("arm", "row", "checkpoint", *judge.PREDS, sep="\t", file=f)
        for arm, rid in order:
            if rid in got[arm]:
                for at in rows[rid]["checkpoints"]:
                    bits = [int(got[arm][rid][at, p]) for p in judge.PREDS]
                    print(arm, rid, at, *bits, sep="\t", file=f)
    with (out / "SHA256SUMS").open("x") as f:
        for path in (out / "manifest.json", raw, Path(__file__)):
            print(judge.F.sha(path), path.name, sep="  ", file=f)


if __name__ == "__main__":
    capture(Path(sys.argv[1]).resolve())
