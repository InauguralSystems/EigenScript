#!/usr/bin/env python3
"""Exercise the image lock against a real Git base and working tree."""

import json
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory


CHECKER = Path(__file__).with_name("dev_image_lock.py").resolve()
PIN = "ghcr.io/inauguralsystems/eigenscript-dev@sha256:" + "a" * 64


def run(cwd, *args):
    return subprocess.run(args, cwd=cwd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)


def main():
    if sys.argv[1:] != ["--selftest"]:
        return 2
    with TemporaryDirectory() as directory:
        root = Path(directory)
        dev = root / ".devcontainer"
        tools = root / "tools"
        dev.mkdir()
        tools.mkdir()
        overlay = dev / "image.yml"
        compose = dev / "docker-compose.yml"
        config = dev / "devcontainer.json"
        dockerfile = dev / "Dockerfile"
        script = tools / "install_release_test_dependencies.sh"
        manifest = tools / "dev_image_packages.txt"
        provenance = tools / "dev_image_inputs.json"
        actual = root / "dpkg-query.txt"
        config.write_text(json.dumps({"service": "app", "dockerComposeFile": [compose.name, overlay.name]}))
        compose.write_text("services:\n  app:\n    platform: linux/amd64\n")
        overlay.write_text(f"services:\n  app:\n    image: {PIN}\n")
        dockerfile.write_text("FROM debian:stable\n")
        script.write_text("true\n")
        (tools / "install_ci_actionlint.sh").write_text("true\n")
        manifest.write_text("gcc\t14.2\n")
        actual.write_bytes(manifest.read_bytes())
        run(root, "git", "init", "-q").check_returncode()

        def refresh():
            result = run(root, sys.executable, CHECKER, "inputs")
            result.check_returncode()
            provenance.write_bytes(result.stdout)

        refresh()
        run(root, "git", "add", ".devcontainer", "tools").check_returncode()
        run(root, "git", "-c", "user.name=fixture", "-c", "user.email=fixture@example.org",
            "-c", "commit.gpgsign=false", "commit", "-qm", "control").check_returncode()

        def expect(description, args, status, marker):
            result = run(root, sys.executable, CHECKER, *args)
            if result.returncode != status or marker.encode() not in result.stdout:
                raise AssertionError(f"{description}: exit {result.returncode}: {result.stdout!r}")
            print(f"PASS: {description}")

        check = ["check", "--base", "HEAD"]
        output = root / "output"
        expect("clean pin resolves", [*check, "--github-output", output], 0, PIN)
        expected_output = f"image={PIN}\ndigest={PIN.split('@')[1]}\n"
        if output.read_text() != expected_output:
            raise AssertionError(f"unexpected job output: {output.read_text()!r}")
        expect("installed package manifest printed", ["manifest", actual], 0, manifest.read_text())
        manifest.write_text("gcc\t14.3\n")
        expect("changed package version rejected", ["manifest", actual], 1, "installed packages differ")
        run(root, "git", "restore", str(manifest)).check_returncode()

        overlay.write_text(overlay.read_text().replace(PIN, PIN.split("@")[0] + ":ci-main"))
        expect("Codespaces rolling tag rejected", check, 1, "by its sha256 digest")
        run(root, "git", "restore", str(overlay)).check_returncode()
        compose.write_text(compose.read_text() + "    build: ..\n")
        expect("Codespaces local build rejected", check, 1, "solely from the pinned overlay")
        run(root, "git", "restore", str(compose)).check_returncode()
        config.write_text(config.read_text().replace('"docker-compose.yml", "image.yml"', '"docker-compose.yml"'))
        expect("missing Codespaces overlay rejected", check, 1, "with the image.yml overlay")
        run(root, "git", "restore", str(config)).check_returncode()
        for source in (dockerfile, script):
            source.write_text(source.read_text().replace("stable", "testing").replace("true", "false"))
            expect(f"{source.name} edit detected", check, 1, "image inputs differ")
            refresh()
            expect(f"{source.name} edit also requires new digest", check, 1, "without moving the committed digest")
            run(root, "git", "restore", str(source), str(provenance)).check_returncode()
    print("PLAN: 10")
    return 0


if __name__ == "__main__":
    sys.exit(main())
