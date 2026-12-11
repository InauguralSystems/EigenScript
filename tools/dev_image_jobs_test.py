"""Exercise the dev-image job rule against isolated workflow edits (#2775)."""

from pathlib import Path
from tempfile import TemporaryDirectory

import yaml

from dev_image_jobs import check


IMAGE = "${{ needs.dev-image.outputs.image }}"
REMOTE = "awalsh128/cache-apt-pkgs-action@0123456789abcdef0123456789abcdef01234567"
INSTALL = "bash tools/install_release_test_dependencies.sh linux"


def action(root, name, steps):
    path = root / ".github" / "actions" / name / "action.yml"
    path.parent.mkdir(parents=True)
    path.write_text(yaml.safe_dump({"runs": {"using": "composite", "steps": steps}}),
                    encoding="utf-8")
    return "./" + path.parent.relative_to(root).as_posix()


def fixture(root):
    (root / "tools").mkdir()
    (root / "tests").mkdir()
    (root / "tools/install_release_test_dependencies.sh").write_text(
        "#!/bin/sh\nsudo apt-get install -y valgrind\n", encoding="utf-8")
    (root / "tests/valgrind_smoke.sh").write_text("#!/bin/sh\ntrue\n", encoding="utf-8")
    (root / "Makefile").write_text("valgrind: build-valgrind\nbuild-valgrind:\n\ttrue\n",
                                    encoding="utf-8")
    jobs = {
        name: {"container": {"image": IMAGE}, "steps": [
            {"uses": "actions/checkout@" + "a" * 40},
            {"name": "Report", "run": "echo 'apt-get install valgrind' # apt install valgrind"},
            {"name": "Check permission", "run": "sudo -n -l apt-get install valgrind"},
            {"name": "Echo user", "run": "sudo --user apt-get echo ok"},
        ]}
        for name in ("valgrind", "bench")
    }
    jobs["valgrind"]["steps"].extend([
        {"name": "Build", "run": "make valgrind"},
        {"name": "Smoke", "run": "cd tests && bash valgrind_smoke.sh"},
    ])
    jobs["release"] = {"steps": [{"uses": action(root, "release", [{"run": INSTALL}])}]}
    return jobs


def plant(root, job, shape):
    steps = job["steps"]
    step = {"name": "Install"}
    if shape == "apt":
        step["run"] = "apt-get update && apt-get install -y valgrind"
    elif shape == "sudo-direct":
        step["run"] = "sudo -n apt-get install -y valgrind"
    elif shape == "sudo-script":
        step["run"] = "sudo -E " + INSTALL
    elif shape == "sudo-options":
        step["run"] = "sudo -nu root --group=root --preserve-env=LANG -- apt-get install -y valgrind"
    elif shape == "off-image":
        del job["container"]
        step["run"] = "sudo apt-get install -y valgrind"
        steps.append(step)
        return ["#2341", "container.image", IMAGE]
    elif shape == "script":
        step["run"] = INSTALL
    elif shape == "action":
        # Local action -> local action -> repository script -> package manager.
        inner = action(root, "inner", [{"run": 'bash "$GITHUB_WORKSPACE/tools/install_release_test_dependencies.sh" linux',
                                       "shell": "bash"}])
        step["uses"] = action(root, "install-valgrind", [{"uses": inner}])
    elif shape in ("action-path", "action-path-expression"):
        ref = "$GITHUB_ACTION_PATH" if shape == "action-path" else "${{ github.action_path }}"
        local = action(root, "install-package", [{"shell": "bash", "run": f'bash "{ref}/install.sh"'}])
        (root / local / "install.sh").write_text("apt-get install -y valgrind\n", encoding="utf-8")
        step["uses"] = local
    elif shape == "working-directory":
        directory = root / "packaging"
        directory.mkdir()
        (directory / "deps.sh").write_text("apt-get install -y valgrind\n", encoding="utf-8")
        step.update({"working-directory": "packaging", "run": "bash ./deps.sh"})
    elif shape == "make-default":
        makefile = root / "Makefile"
        makefile.write_text("default-target:\n\tapt-get install -y valgrind\n" +
                            makefile.read_text(encoding="utf-8"), encoding="utf-8")
        step["run"] = "make"
    elif shape == "remote-action":
        step["uses"] = REMOTE
        steps.append(step)
        return ["Install", REMOTE.split("@")[0]]
    elif shape == "local-remote-action":
        inner = action(root, "inner", [{"uses": REMOTE}])
        step["uses"] = action(root, "vg", [{"uses": inner}])
        steps.append(step)
        return ["Install", ".github/actions/inner", REMOTE.split("@")[0]]
    elif shape in ("make-generated-link", "make-generated-object"):
        link = "apt-get install valgrind" if shape.endswith("link") else "true"
        obj = "apt-get install valgrind" if shape.endswith("object") else "true"
        # The valgrind binary and object recipes in the real Makefile are
        # emitted by foreach/eval/call. The marked '+' line must stay inert.
        (root / "Makefile").write_text(
            "VARIANTS := valgrind other\nvalgrind: build/valgrind/eigenscript\n"
            "define VARIANT_RULES\n"
            "build/$(1)/eigenscript: build/$(1)/example.o\n"
            f"\t+touch executed-in-check\n\t{link}\n"
            f"build/$(1)/%.o:\n\t{obj}\n"
            "endef\n$(foreach V,$(VARIANTS),$(eval $(call VARIANT_RULES,$(V))))\n",
            encoding="utf-8")
        return ["Build", "apt-get"]
    elif shape == "make":
        with (root / "Makefile").open("a", encoding="utf-8") as target:
            target.write("\tapt install -y valgrind\n")
        return ["Build", "apt"]
    elif shape == "nested":
        with (root / "tests/valgrind_smoke.sh").open("a", encoding="utf-8") as script:
            script.write("bash ../tools/install_release_test_dependencies.sh linux\n")
        return ["Smoke", "apt-get"]
    elif shape == "dpkg":
        step["run"] = "dpkg -i cached.deb"
        steps.append(step)
        return ["Install", "dpkg"]
    else:
        raise ValueError(shape)
    steps.append(step)
    return ["Install", "apt-get"]


def load_yaml(path):
    return yaml.safe_load(path.read_text(encoding="utf-8"))


def selftest():
    common = ("apt", "off-image", "action", "script", "remote-action", "local-remote-action")
    cases = [(job, shape) for job in ("valgrind", "bench") for shape in common]
    cases += [("valgrind", "make"), ("valgrind", "nested"), ("bench", "dpkg"),
              ("bench", "action-path"), ("bench", "action-path-expression"),
              ("bench", "working-directory"), ("bench", "make-default"),
              ("valgrind", "make-generated-link"), ("valgrind", "make-generated-object")]
    cases += [("bench", shape) for shape in ("sudo-direct", "sudo-script", "sudo-options")]
    with TemporaryDirectory() as directory:
        root = Path(directory)
        errors = check(root, fixture(root), load_yaml)
        if errors:
            raise SystemExit(f"FAIL: dev-image control: {errors}")
    print("PASS: control with unrelated install and quoted package command")
    for name, shape in cases:
        with TemporaryDirectory() as directory:
            root = Path(directory)
            jobs = fixture(root)
            expected = ["[dev-image-jobs]", f"ci.yml:{name}", *plant(root, jobs[name], shape)]
            errors = check(root, jobs, load_yaml)
            if not any(all(word in line for word in expected) for line in errors):
                raise SystemExit(f"FAIL: {name}-{shape}: "
                                 f"expected {expected} together, got {errors}")
            if (root / "executed-in-check").exists():
                raise SystemExit(f"FAIL: {name}-{shape}: dry-run executed a recipe")
            print(f"PASS: {name}-{shape}")
    print(f"PLAN: {1 + len(cases)}")
