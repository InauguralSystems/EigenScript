"""Check the scheduled native jobs and exercise their actual verdict steps."""

import re
from pathlib import Path
import subprocess
import tempfile

import yaml


def require(ok, message):
    if not ok:
        raise SystemExit(f"nightly macOS: {message}")


def check_step(step):
    require(not step.get("continue-on-error") and "if" not in step,
            f"expected unconditional coverage: {step.get('name', step.get('uses'))}")


def run(script, cwd, env, expected):
    result = subprocess.run(["bash", "-eo", "pipefail", "-c", script],
                            cwd=cwd, env=env, capture_output=True, text=True)
    require(result.returncode == expected,
            f"wanted {expected}, got {result.returncode}: {result.stdout} {result.stderr}")


nightly = yaml.safe_load(Path(".github/workflows/nightly.yml").read_text())
require(nightly[True]["schedule"], "missing schedule")
jobs = nightly["jobs"]
release = jobs["release-dry-run"]
require(release["runs-on"] == "${{ matrix.os }}" and
        release["strategy"]["fail-fast"] is False, "release runner or fail-fast changed")
require(jobs["macos-arm64"]["runs-on"] == "macos-latest", "wrong native runner")
report = jobs["report"]
require(report["if"] == "always()" and report["permissions"]["issues"] == "write",
        "report must run after failure and be able to update issues")
notify, verdict = report["steps"]
check_step(notify)
require(not verdict.get("continue-on-error"), "red nightly verdict is advisory")

# Run the real suite commands against a controlled runner and the real reporter
# against a recording gh. No token or network access is needed for the plants.
with tempfile.TemporaryDirectory() as d:
    root = Path(d)
    (root / "src").mkdir()
    (root / "tests").mkdir()
    (root / "tests/run_all_tests.sh").write_text('exit "$PLANT"\n')
    gh = root / "gh"
    gh.write_text('#!/bin/bash\necho "$@" >> calls\n'
                  'if [[ "$1 $2" == "issue list" ]]; then echo "$EXISTING"; fi\n')
    gh.chmod(0o755)
    for label, runner in [("native", "macos-latest"), ("macos-arm64", "macos-latest"),
                          ("macos-x86_64", "macos-15-intel")]:
        native = label == "native"
        key = "macos-arm64" if native else "release-dry-run"
        job = jobs[key]
        check_step(job)
        if native:
            steps = job["steps"]
        else:
            action = "./.github/actions/release-build"
            call, = [st for st in job["steps"] if st.get("uses") == action]
            check_step(call)
            require({"os": runner, "label": label} in job["strategy"]["matrix"]["include"]
                    and call["with"] == {"label": "${{ matrix.label }}", "runner": "${{ matrix.os }}"},
                    f"missing release leg {label}")
            (root / f"eigenscript-{label}").touch()
            steps = yaml.safe_load(Path(action, "action.yml").read_text())["runs"]["steps"]
        suite, = [st for st in steps if "bash run_all_tests.sh" in st.get("run", "")]
        check_step(suite)
        require(suite.get("shell", "bash") == "bash" and key in report["needs"] and
                f"needs.{key}.result != 'success'" in verdict["if"].split(" || "),
                f"{key} must fail the nightly run")
        result = "ARM_RESULT" if native else "RELEASE_RESULT"
        require(notify["env"][result] == "${{ needs." + key + ".result }}",
                f"{key} must reach the reporter")
        env = dict(PATH=f"{root}:/usr/bin:/bin", REPO="fixture", DEFAULT_BRANCH="main",
                   RUN_REF="refs/heads/main", RUN_URL="fixture-run", ARTIFACT_LABEL=label,
                   ARM_RESULT="success", MAC_RESULT="success", ST_RESULT="success",
                   VG_RESULT="success", RELEASE_RESULT="success", EXISTING="")
        calls = root / "calls"
        run(suite["run"], root, dict(env, PLANT="0"), 0)
        run(notify["run"], root, env, 0)
        require("issue create" not in calls.read_text(), "green run opened an issue")
        run(suite["run"], root, dict(env, PLANT="43"), 43)
        env[result] = "failure"
        for number, expected in [("", "issue create"), ("42", "issue comment 42")]:
            calls.write_text("")
            run(notify["run"], root, dict(env, EXISTING=number), 0)
            log = calls.read_text()
            require(expected in log and "(failure)" in log and "fixture-run" in log,
                    f"{label} failure did not reach {expected}")
        script = re.sub(r"\$\{\{ needs\.([\w-]+)\.result \}\}",
                        lambda m: "failure" if m[1] == key else "success", verdict["run"])
        run(script, root, env, 1)
        print(f"{label}: green control, exit 43, issue create/update and red verdict passed")
