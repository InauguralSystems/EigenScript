"""Read GitHub Actions job and step conditions for the CI tier checks."""

import re
import sys


TEMPLATE_TOKENS = re.compile(r"'|\$\{\{|\}\}")


def condition_expression(value):
    """Return a bare or single templated expression, or None for an invalid template."""
    raw = str(value)
    if "${{" not in raw:
        return raw.strip()
    if raw.startswith("${{"):
        # A delimiter in a single-quoted string is data. A doubled quote
        # toggles twice, leaving the scanner inside the same string.
        quoted = False
        for token in TEMPLATE_TOKENS.finditer(raw, 3):
            if token[0] == "'":
                quoted = not quoted
            elif not quoted:
                if token[0] == "}}" and token.end() == len(raw):
                    return raw[3:token.start()].strip() or None
                break
    return None


def dispatch_table(path, label):
    import yaml

    with open(path, encoding="utf-8") as workflow:
        doc = yaml.safe_load(workflow)
    jobs = doc.get("jobs") or {}
    if not jobs:
        raise SystemExit("dispatch-table: workflow has no jobs")
    on = doc.get("on", doc.get(True)) or {}
    dispatch = (on.get("workflow_dispatch") or {}) if isinstance(on, dict) else {}
    inputs = dispatch.get("inputs") or {}
    choices = ((inputs.get("lanes") or {}).get("options") or ["default"])
    conditions = {}
    for jid, job in jobs.items():
        c = condition_expression(job.get("if", ""))
        if c is None:
            raise SystemExit(f"dispatch-table: {path}:{jid}: job `if:` must be a bare condition or one complete template")
        conditions[jid] = c
    def selected(event, lane=None):
        out = []
        for jid, job in jobs.items():
            c = conditions[jid]
            if event != "workflow_dispatch" and "github.event_name == 'workflow_dispatch'" in c:
                continue
            if event == "push" and "github.event_name != 'push'" in c:
                continue
            if event != "push" and "github.event_name == 'push'" in c:
                continue
            if event == "pull_request" and "github.event_name != 'pull_request'" in c:
                continue
            if event == "workflow_dispatch" and lane not in (None, "default", "all"):
                declared = str((job.get("env") or {}).get("CI_DISPATCH_LANES", "")).split(",")
                if lane not in declared:
                    continue
            out.append(jid)
        return out
    print(f"| workflow | event / lane | jobs selected | derived job ids |")
    print("|---|---|---:|---|")
    for event in ("push", "pull_request", "merge_group"):
        picked = selected(event)
        print(f"| {label} | {event} | {len(picked)} | {', '.join(picked)} |")
    for lane in choices:
        picked = selected("workflow_dispatch", lane)
        print(f"| {label} | workflow_dispatch / {lane} | {len(picked)} | {', '.join(picked)} |")


if __name__ == "__main__":
    dispatch_table(*sys.argv[1:])
