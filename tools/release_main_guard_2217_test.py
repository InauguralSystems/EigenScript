#!/usr/bin/env python3
"""Self-test and workflow wiring check for the issue #2217 release guard."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

import yaml

ROOT = Path(__file__).resolve().parents[1]
GUARD = ROOT / "tools/release_main_guard.sh"
REVIEW_GUARD = ROOT / "tools/release_review_guard.sh"
RELEASE_WORKFLOW = ROOT / ".github/workflows/release.yml"
DOCKERFILE = ROOT / "Dockerfile"
failures = 0
checks = 0


def check(ok: bool, message: str) -> None:
    global failures, checks
    checks += 1
    if ok:
        print(f"PASS: {message}")
    else:
        failures += 1
        print(f"FAIL: {message}")


def git(repo: Path, *args: str) -> str:
    return subprocess.check_output(["git", *args], cwd=repo, text=True).strip()


def guard(repo: Path, event: str, ref: str, sha: str, marker: Path | None = None,
          tag: str = ""):
    env = os.environ.copy()
    env.update(RELEASE_EVENT_NAME=event, RELEASE_REF=ref, RELEASE_SHA=sha,
               RELEASE_TAG=tag)
    command = ["sh", str(GUARD)]
    if marker is not None:
        command += ["&&", "touch", str(marker)]
        return subprocess.run(" ".join(command), cwd=repo, env=env, shell=True,
                              text=True, capture_output=True)
    return subprocess.run(command, cwd=repo, env=env, text=True, capture_output=True)


def review_guard(repo: Path, tag: str):
    env = os.environ.copy()
    env["TAG"] = tag
    return subprocess.run(["sh", str(REVIEW_GUARD)], cwd=repo, env=env,
                          text=True, capture_output=True)


def distribution_checks(release_path: Path, dockerfile_path: Path) -> int:
    steps = yaml.safe_load(release_path.read_text())["jobs"]["release"]["steps"]
    problems = []

    def inputs(action):
        matches = [step["with"] for step in steps if step.get("uses", "").startswith(action + "@")]
        return matches[0] if len(matches) == 1 else {}

    checkout = inputs("actions/checkout")
    commands = [step.get("run", "").strip() for step in steps]
    if (checkout.get("ref") != "${{ needs.tag.outputs.tag }}" or
            checkout.get("path") != "source" or "cp source/LICENSE LICENSE" not in commands):
        problems.append("release job does not isolate the tagged LICENSE")
    upload = inputs("softprops/action-gh-release").get("files", "").splitlines()
    if upload != ["eigenscript-*", "LICENSE", "CHECKSUMS", "attestation.sigstore.json"]:
        problems.append("release upload list does not include LICENSE or changed its asset set")
    if "sha256sum eigenscript-* LICENSE > CHECKSUMS" not in [
            line.strip() for script in commands for line in script.splitlines()]:
        problems.append("CHECKSUMS does not cover LICENSE")
    attest = inputs("actions/attest-build-provenance").get("subject-path", "")
    if attest.splitlines() != ["eigenscript-*", "LICENSE"]:
        problems.append("build provenance does not cover LICENSE")

    # Require the last filesystem change in the final stage to install the license.
    instructions = [line.strip() for line in dockerfile_path.read_text().splitlines()
                    if line.strip() and not line.lstrip().startswith("#")]
    writes = [line for line in instructions
              if line.split()[0].upper() in {"FROM", "RUN", "COPY", "ADD"}]
    expected_copy = "COPY --from=builder /src/LICENSE /usr/share/doc/eigenscript/LICENSE"
    if not writes or writes[-1] != expected_copy:
        problems.append("final Docker stage does not install LICENSE at the standard path")
    for problem in problems:
        print(f"RED: {problem}")
    if not problems:
        print("distribution licenses: OK")
    return 1 if problems else 0


def workflow_checks() -> None:
    release = RELEASE_WORKFLOW.read_text()
    docker = (ROOT / ".github/workflows/docker.yml").read_text()
    release_guard = release.find("name: Require commit on main")
    create_tag = release.find("name: Create tag")
    check(release_guard >= 0 and release_guard < create_tag,
          "release ancestry guard runs before tag creation")
    docker_guard = docker.find("name: Require commit on main")
    login = docker.find("name: Log in to GitHub Container Registry")
    push = docker.find("name: Build and push")
    check(docker_guard >= 0 and docker_guard < login and docker_guard < push,
          "Docker ancestry guard runs before registry login and every push")
    for name, text in (("release", release), ("Docker", docker)):
        check("RELEASE_SHA: ${{ github.sha }}" in text and
              "RELEASE_REF: ${{ github.ref }}" in text and
              "RELEASE_EVENT_NAME: ${{ github.event_name }}" in text,
              f"{name} guard binds expressions through env")
    check("run: sh tools/release_review_guard.sh" in release,
          "release workflow runs the review ancestry guard")
    review = REVIEW_GUARD.read_text()
    check("git merge-base --is-ancestor \"$reviewed\" \"$release\"" in review,
          "release review Range candidate must precede the release commit")
    check(all(path in review for path in ("docs/release-reviews/**", "VERSION",
                                          "CHANGELOG.md")),
          "post-review allowlist is limited to documented release bookkeeping")
    check(distribution_checks(RELEASE_WORKFLOW, DOCKERFILE) == 0,
          "release assets and final Docker stage carry LICENSE")


def main() -> int:
    if len(sys.argv) == 4 and sys.argv[1] == "--check-distribution":
        return distribution_checks(Path(sys.argv[2]), Path(sys.argv[3]))
    if len(sys.argv) != 2 or sys.argv[1] != "--selftest":
        print(f"usage: {Path(sys.argv[0]).name} --selftest", file=sys.stderr)
        return 2
    workflow_checks()
    with tempfile.TemporaryDirectory(prefix="eigs-2217-") as tmp:
        root = Path(tmp)
        release_plant = root / "release.yml"
        docker_plant = root / "Dockerfile"
        release_text = RELEASE_WORKFLOW.read_text()
        docker_text = DOCKERFILE.read_text()
        upload_license = "            eigenscript-*\n            LICENSE\n"
        before_upload, separator, after_upload = release_text.rpartition(upload_license)
        planted_release = (before_upload + "            eigenscript-*\n" + after_upload
                           if separator else release_text)
        release_plant.write_text(planted_release)
        docker_plant.write_text(docker_text)
        release_result = subprocess.run(
            [sys.executable, __file__, "--check-distribution",
             str(release_plant), str(docker_plant)], text=True, capture_output=True)
        check(release_result.returncode == 1 and
              "release upload list does not include LICENSE" in release_result.stdout,
              "removing LICENSE from the release upload list is RED")
        release_plant.write_text(release_text)
        docker_plant.write_text(docker_text.replace(
            "COPY --from=builder /src/LICENSE /usr/share/doc/eigenscript/LICENSE\n",
            "", 1))
        docker_result = subprocess.run(
            [sys.executable, __file__, "--check-distribution",
             str(release_plant), str(docker_plant)], text=True, capture_output=True)
        check(docker_result.returncode == 1 and
              "final Docker stage does not install LICENSE" in docker_result.stdout,
              "removing LICENSE from the final Docker stage is RED")
        expected = "COPY --from=builder /src/LICENSE /usr/share/doc/eigenscript/LICENSE"
        for plant in ("# " + expected, expected + "\nRUN rm -f /usr/share/doc/eigenscript/LICENSE"):
            docker_plant.write_text(docker_text.replace(expected, plant))
            check(distribution_checks(RELEASE_WORKFLOW, docker_plant) == 1,
                  f"invalid final license instruction is RED ({plant.splitlines()[-1]})")
        checksum = "sha256sum eigenscript-* LICENSE > CHECKSUMS"
        release_plant.write_text(release_text.replace(
            checksum, "sha256sum eigenscript-* > CHECKSUMS # " + checksum))
        check(distribution_checks(release_plant, DOCKERFILE) == 1,
              "a checksum comment cannot supply LICENSE")

        steps = yaml.safe_load(release_text)["jobs"]["release"]["steps"]
        checkout = next(s["with"]["path"] for s in steps if "actions/checkout@" in s.get("uses", ""))
        patterns = next(s["with"]["files"] for s in steps if "files" in s.get("with", {}))
        stage = root / "stage"
        (stage / checkout).mkdir(parents=True)
        (stage / checkout / "eigenscript-plant.txt").touch()
        (stage / "eigenscript-linux").touch()
        binaries = {p.name for pattern in patterns.splitlines() for p in stage.glob(pattern)}
        check(binaries == {"eigenscript-linux"}, "upload glob excludes a repository-root plant")
        remote = root / "remote.git"
        work = root / "work"
        subprocess.run(["git", "init", "--bare", "-q", str(remote)], check=True)
        subprocess.run(["git", "init", "-q", "-b", "main", str(work)], check=True)
        git(work, "config", "user.email", "plant@example.invalid")
        git(work, "config", "user.name", "Issue 2217 plant")
        (work / "base").write_text("reviewed\n")
        git(work, "add", "base")
        git(work, "commit", "-qm", "reviewed main tip")
        main_sha = git(work, "rev-parse", "HEAD")
        git(work, "remote", "add", "origin", str(remote))
        git(work, "push", "-q", "-u", "origin", "main")

        # Plant an older on-main tag, then advance main.  Actions checks out the
        # tip at depth one before an idempotent dispatch resolves that old tag.
        git(work, "tag", "-a", "v9.9.7", "-m", "older on-main tag", main_sha)
        git(work, "push", "-q", "origin", "refs/tags/v9.9.7")
        (work / "tip").write_text("newer main tip\n")
        git(work, "add", "tip")
        git(work, "commit", "-qm", "advance main")
        tip_sha = git(work, "rev-parse", "HEAD")
        git(work, "push", "-q", "origin", "main")
        shallow = root / "shallow"
        subprocess.run(["git", "clone", "-q", "--depth=1", "--branch", "main",
                        remote.as_uri(), str(shallow)], check=True)
        check((shallow / ".git/shallow").is_file(),
              "existing-tag plant really uses a depth-one main checkout")
        old_on_main = guard(shallow, "workflow_dispatch", "refs/heads/main",
                            tip_sha, tag="v9.9.7")
        check(old_on_main.returncode == 0,
              "depth-one dispatch accepts an older existing on-main tag")

        clean = guard(work, "workflow_dispatch", "refs/heads/main", tip_sha)
        check(clean.returncode == 0,
              "clean control accepts main tip with exit 0")

        git(work, "checkout", "-qb", "plant")
        (work / "plant").write_text("unreviewed\n")
        git(work, "add", "plant")
        git(work, "commit", "-qm", "unreviewed plant")
        plant_sha = git(work, "rev-parse", "HEAD")
        marker = root / "pushed"
        planted = guard(work, "push", "refs/tags/v9.9.9", plant_sha, marker)
        check(planted.returncode == 1 and "::error::" in planted.stderr,
              "off-main tag plant exits 1 with ::error")
        check(not marker.exists(),
              "off-main Docker plant reaches no simulated push")

        git(work, "tag", "-a", "v9.9.8", "-m", "off-main tag")
        git(work, "push", "-q", "origin", "refs/tags/v9.9.8")
        git(work, "checkout", "-q", "main")
        existing = guard(work, "workflow_dispatch", "refs/heads/main", main_sha,
                         tag="v9.9.8")
        check(existing.returncode == 1 and "::error::" in existing.stderr,
              "existing off-main tag cannot bypass a dispatch from main")

        dispatched = guard(work, "workflow_dispatch", "refs/heads/plant", main_sha)
        check(dispatched.returncode == 1 and "::error::" in dispatched.stderr,
              "dispatch from a non-main ref exits 1 with ::error")

        # A review describes the candidate before its own record is committed.
        # Only the release procedure's documented bookkeeping may follow it.
        review_remote = root / "review-remote.git"
        review_work = root / "review-work"
        subprocess.run(["git", "init", "--bare", "-q", str(review_remote)], check=True)
        subprocess.run(["git", "init", "-q", "-b", "main", str(review_work)], check=True)
        git(review_work, "config", "user.email", "review@example.invalid")
        git(review_work, "config", "user.name", "Review plant")
        (review_work / "candidate").write_text("reviewed candidate\n")
        (review_work / "VERSION").write_text("9.9.9\n")
        (review_work / "CHANGELOG.md").write_text("## [Unreleased]\n")
        fragment = review_work / "changes/fixed/3162-example.md"
        fragment.parent.mkdir(parents=True)
        fragment.write_text("- Fixture entry\n")
        cutter = review_work / "tools/changelog_fragments.sh"
        cutter.parent.mkdir()
        cutter.write_bytes((ROOT / "tools/changelog_fragments.sh").read_bytes())
        git(review_work, "add", ".")
        git(review_work, "commit", "-qm", "reviewed candidate")
        reviewed = git(review_work, "rev-parse", "HEAD")
        git(review_work, "tag", "-a", "v9.9.9", "-m", "previous release")
        git(review_work, "remote", "add", "origin", str(review_remote))
        git(review_work, "push", "-q", "origin", "main", "refs/tags/v9.9.9")
        record = review_work / "docs/release-reviews/v10.0.0.md"
        record.parent.mkdir(parents=True)
        record.write_text(f"Range: v9.9.9..{reviewed}\nVerdict: PASS\n")
        git(review_work, "add", str(record.relative_to(review_work)))
        git(review_work, "commit", "-qm", "commit release review")
        review_commit = git(review_work, "rev-parse", "HEAD")
        recorded = review_guard(review_work, "v10.0.0")
        check(recorded.returncode == 0,
              "review record committed after its candidate passes")

        def verdict_plant(body: str):
            record.write_text(f"Range: v9.9.9..{reviewed}\n{body}")
            git(review_work, "add", str(record.relative_to(review_work)))
            git(review_work, "commit", "-qm", "review verdict plant")
            return review_guard(review_work, "v10.0.0")

        unfilled = verdict_plant("Verdict: VERDICT_LINE\n")
        check(unfilled.returncode == 1 and "VERDICT_LINE" in unfilled.stderr,
              "an unfilled Verdict token is RED")
        git(review_work, "reset", "--hard", review_commit)

        not_pass = verdict_plant("Verdict: clean\n")
        check(not_pass.returncode == 1 and "must record 'Verdict: PASS'" in not_pass.stderr,
              "a Verdict other than PASS is RED")
        git(review_work, "reset", "--hard", review_commit)

        later_pass = verdict_plant("Verdict: FAIL\nVerdict: PASS\n")
        check(later_pass.returncode == 1,
              "a later PASS cannot override the first Verdict line")
        git(review_work, "reset", "--hard", review_commit)

        outside_span = verdict_plant("Verdict: PASS\nCANDIDATE_SHA\n")
        check(outside_span.returncode == 1 and "CANDIDATE_SHA" in outside_span.stderr,
              "an unfilled token outside a code span is RED")
        git(review_work, "reset", "--hard", review_commit)

        general_token = verdict_plant("Verdict: PASS\nFOO_BAR\n")
        check(general_token.returncode == 1 and "FOO_BAR" in general_token.stderr,
              "an unfilled token outside the old fixed list is RED")
        git(review_work, "reset", "--hard", review_commit)

        passed_word = verdict_plant("Verdict: PASSED\n")
        check(passed_word.returncode == 1,
              "a Verdict word that only starts with PASS is RED")
        git(review_work, "reset", "--hard", review_commit)

        long_fence = verdict_plant(
            "Verdict: PASS\n````\n```\n````\nCANDIDATE_SHA\n")
        check(long_fence.returncode == 1 and "CANDIDATE_SHA" in long_fence.stderr,
              "a shorter fence line inside a longer fence does not close it")
        git(review_work, "reset", "--hard", review_commit)

        mixed_fence = verdict_plant("Verdict: PASS\n```\n~~~\n```\nCANDIDATE_SHA\n")
        check(mixed_fence.returncode == 1 and "CANDIDATE_SHA" in mixed_fence.stderr,
              "a tilde line does not close a backtick fence")
        git(review_work, "reset", "--hard", review_commit)

        inline_triple = verdict_plant("Verdict: PASS\n```x```\nCANDIDATE_SHA\n")
        check(inline_triple.returncode == 1 and "CANDIDATE_SHA" in inline_triple.stderr,
              "a one-line triple-backtick span is not a fence")
        git(review_work, "reset", "--hard", review_commit)

        unclosed = verdict_plant("Verdict: PASS\n```\nCANDIDATE_SHA\n")
        check(unclosed.returncode == 1 and "never closed" in unclosed.stderr,
              "an unclosed fence is RED")
        git(review_work, "reset", "--hard", review_commit)

        escaped = verdict_plant("Verdict: PASS\nSee \\`CANDIDATE_SHA\\`.\n")
        check(escaped.returncode == 1 and "CANDIDATE_SHA" in escaped.stderr,
              "backslash-escaped backticks do not hide a token")
        git(review_work, "reset", "--hard", review_commit)

        span_backslash = verdict_plant(
            "Verdict: PASS\nSee `x\\` CANDIDATE_SHA `y`.\n")
        check(span_backslash.returncode == 1 and "CANDIDATE_SHA" in span_backslash.stderr,
              "a backslash ending a code span does not hide a token")
        git(review_work, "reset", "--hard", review_commit)

        escaped_run = verdict_plant("Verdict: PASS\nSee \\`` CANDIDATE_SHA ``.\n")
        check(escaped_run.returncode == 1 and "CANDIDATE_SHA" in escaped_run.stderr,
              "an escaped backtick leaves an unmatched run, not a span")
        git(review_work, "reset", "--hard", review_commit)

        double_span = verdict_plant("Verdict: PASS\nSee ``x` CANDIDATE_SHA`` here.\n")
        check(double_span.returncode == 0,
              "a double-backtick span may hold a single backtick and a token")
        git(review_work, "reset", "--hard", review_commit)

        indented_close = verdict_plant(
            "Verdict: PASS\n\n```\nx\n   ```\n\nCANDIDATE_SHA\n")
        check(indented_close.returncode == 1 and "CANDIDATE_SHA" in indented_close.stderr,
              "a closing fence indented three spaces closes the block")
        git(review_work, "reset", "--hard", review_commit)

        uneven_runs = verdict_plant("Verdict: PASS\nSee ` CANDIDATE_SHA ``.\n")
        check(uneven_runs.returncode == 1 and "CANDIDATE_SHA" in uneven_runs.stderr,
              "backtick runs of different lengths do not make a span")
        git(review_work, "reset", "--hard", review_commit)

        fenced_verdict = verdict_plant("```\nVerdict: FAIL\n```\nVerdict: PASS\n")
        check(fenced_verdict.returncode == 0,
              "a Verdict quoted in a fenced example is not the record's verdict")
        git(review_work, "reset", "--hard", review_commit)

        fenced_pass = verdict_plant("```\nVerdict: PASS\n```\nVerdict: FAIL\n")
        check(fenced_pass.returncode == 1,
              "a fenced PASS example cannot stand in for a real FAIL")
        git(review_work, "reset", "--hard", review_commit)

        inside_span = verdict_plant("Verdict: PASS\nSee `CANDIDATE_SHA` and `REVIEW_TOKEN`.\n")
        check(inside_span.returncode == 0,
              "placeholder-shaped tokens inside code spans are ignored")
        git(review_work, "reset", "--hard", review_commit)

        fenced = verdict_plant("Verdict: PASS\n```\nREVIEW_TOKEN\n```\n")
        check(fenced.returncode == 0,
              "placeholder-shaped tokens inside fenced blocks are ignored")
        git(review_work, "reset", "--hard", review_commit)

        (review_work / "unreviewed-code.c").write_text("unreviewed\n")
        git(review_work, "add", "unreviewed-code.c")
        git(review_work, "commit", "-qm", "unreviewed code plant")
        unreviewed = review_guard(review_work, "v10.0.0")
        check(unreviewed.returncode == 1 and
              "unreviewed-code.c" in unreviewed.stderr,
              "unreviewed code after Range candidate fails by path name")

        git(review_work, "reset", "--hard", review_commit)
        (review_work / "VERSION").write_text("10.0.0\n")
        (review_work / "CHANGELOG.md").write_text("# v10.0.0\n")
        git(review_work, "add", "VERSION", "CHANGELOG.md")
        git(review_work, "commit", "-qm", "release bookkeeping")
        bookkeeping = review_guard(review_work, "v10.0.0")
        check(bookkeeping.returncode == 0,
              "documented VERSION and CHANGELOG bookkeeping passes")

        git(review_work, "reset", "--hard", review_commit)
        fragment.unlink()
        git(review_work, "commit", "-qam", "delete without a cut")
        check(review_guard(review_work, "v10.0.0").returncode != 0,
              "fragment deletion without a version cut fails")

        git(review_work, "reset", "--hard", review_commit)
        subprocess.run(["bash", str(cutter), "cut", "10.0.0", "2099-01-01"],
                       cwd=review_work, check=True)
        git(review_work, "commit", "-qam", "consume fixture")
        check(review_guard(review_work, "v10.0.0").returncode == 0,
              "review record and reproducible fragment consumption pass together")
        (review_work / "CHANGELOG.md").write_text("missing entry\n")
        git(review_work, "commit", "-qam", "lose fixture entry")
        check(review_guard(review_work, "v10.0.0").returncode != 0,
              "fragment deletion with a non-reproducing changelog fails")

    print(f"PLAN: {checks}")
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
