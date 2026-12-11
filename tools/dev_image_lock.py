#!/usr/bin/env python3
"""Read and verify the image shared by Linux CI jobs and Codespaces."""

import argparse
import difflib
import json
import os
import re
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory

import yaml


OVERLAY = Path(".devcontainer/image.yml")
PROVENANCE = Path("tools/dev_image_inputs.json")
MANIFEST = Path("tools/dev_image_packages.txt")
IMAGE = re.compile(r"ghcr\.io/inauguralsystems/eigenscript-dev@(sha256:[0-9a-f]{64})")


def git(*args, env=None):
    return subprocess.check_output(["git", *args], env=env, text=True).strip()


def image_inputs():
    # The pin is an output. Hash the rest of the actual worktree (including
    # uncommitted Dockerfile edits during refresh) without touching the index.
    with TemporaryDirectory() as directory:
        env = dict(os.environ, GIT_INDEX_FILE=str(Path(directory) / "index"))
        git("add", "--", ".devcontainer", f":!{OVERLAY}", env=env)
        tree = git("write-tree", "--prefix=.devcontainer/", env=env)
    return {
        "devcontainer_tree": tree,
        "install_script": git("hash-object", "tools/install_release_test_dependencies.sh"),
        "install_actionlint": git("hash-object", "tools/install_ci_actionlint.sh"),
    }


def pinned_image(source):
    overlay = yaml.safe_load(source)
    services = overlay.get("services") if isinstance(overlay, dict) else None
    app = services.get("app") if isinstance(services, dict) else None
    image = app.get("image") if isinstance(app, dict) else None
    if not isinstance(image, str) or not IMAGE.fullmatch(image):
        raise ValueError(f"{OVERLAY} must name the dev image by its sha256 digest")
    if overlay != {"services": {"app": {"image": image}}}:
        raise ValueError(f"{OVERLAY} must contain only the pinned app image")
    return image


def check(base, output):
    image = pinned_image(OVERLAY.read_text())
    config = json.loads(Path(".devcontainer/devcontainer.json").read_text())
    if (config.get("service") != "app" or
            config.get("dockerComposeFile") != ["docker-compose.yml", OVERLAY.name]):
        raise ValueError("Codespaces must open the app service with the image.yml overlay")
    compose = yaml.safe_load(Path(".devcontainer/docker-compose.yml").read_text())
    if {"image", "build"} & compose["services"]["app"].keys():
        raise ValueError("Codespaces app must take its image solely from the pinned overlay")
    inputs = image_inputs()
    if inputs != json.loads(PROVENANCE.read_text()):
        raise ValueError(f"image inputs differ from {PROVENANCE}; refresh the image")
    if base:
        # On introduction of the pin there is no previous digest to compare.
        fork_point = git("merge-base", "HEAD", base)
        if git("ls-tree", fork_point, "--", str(OVERLAY)):
            old_image = pinned_image(git("show", f"{fork_point}:{OVERLAY}"))
            old_inputs = json.loads(git("show", f"{fork_point}:{PROVENANCE}"))
            if image == old_image and inputs != old_inputs:
                raise ValueError("image inputs changed without moving the committed digest")
    if output:
        with output.open("a") as stream:
            stream.write(f"image={image}\ndigest={image.split('@')[1]}\n")
    print(f"dev-image: OK {image}")


def check_manifest(actual_file):
    expected = MANIFEST.read_bytes()
    actual = actual_file.read_bytes()
    if not actual:
        raise ValueError(f"{actual_file}: dpkg-query returned an empty manifest")
    if expected != actual:
        diff = difflib.diff_bytes(difflib.unified_diff, expected.splitlines(True),
                                  actual.splitlines(True), bytes(MANIFEST), bytes(actual_file))
        sys.stderr.buffer.writelines(diff)
        raise ValueError("installed packages differ from the committed manifest")
    sys.stdout.buffer.write(actual)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="command", required=True)
    modes.add_parser("inputs", help="print the current build input hashes")
    check_args = modes.add_parser("check", help="verify the lock and optional PR base")
    check_args.add_argument("--base")
    check_args.add_argument("--github-output", type=Path)
    manifest = modes.add_parser("manifest", help="compare and print the installed packages")
    manifest.add_argument("actual_file", type=Path, help="output of LC_ALL=C dpkg-query -W")
    args = parser.parse_args()
    try:
        if args.command == "check":
            check(args.base, args.github_output)
        elif args.command == "inputs":
            print(json.dumps(image_inputs(), indent=2))
        else:
            check_manifest(args.actual_file)
    except (KeyError, TypeError, ValueError, OSError, subprocess.CalledProcessError, yaml.YAMLError) as exc:
        print(f"FAIL: dev-image: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
