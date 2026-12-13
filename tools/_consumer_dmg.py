"""Validate DMG's one omitted ROM against its separately counted run."""

from pathlib import Path
import re
import sys


# Same anchored, ASCII status token as consumer_skip_check. Read by LF only,
# as awk does, so arbitrary bytes in a consumer log do not change accounting.
SKIP = re.compile(r"^\s*skip(?:\s|:|$)", re.I | re.ASCII)
OMITTED = re.compile(r"skip \(allowlisted\): cpu:cpu_instrs: \S.*")
INDIVIDUAL = {f"individual_{i:02d}" for i in range(1, 12)}
TIMING = {"instr_timing", "mem_timing", "mem_timing_2", "interrupt_time"}
ROM = re.compile(r"ok: rom=(\w+)( budget=120000000)? cycles=[1-9][0-9]* rss_kb=([1-9][0-9]{0,4})")


# DMG's UI oracle deliberately corrupts each panel. Only its complete
# sequence of diagnostics, adjacent catches and final pass can explain FAILs.
UI_PROBES = (("1/256 memory cells", "mem"), ("1 disasm rows", "disasm"),
             ("64/24576 tile pixels", "tiles"), ("1 OAM rows", "OAM"))


def ui_probes_passed(lines):
    failures = [i for i, line in enumerate(lines) if line.startswith("FAIL:")]
    if not failures:
        return "PASS: debugger UI oracle" not in lines
    if len(failures) != len(UI_PROBES) or not failures[0]:
        return False
    start = failures[0]
    end = start + 2 * len(UI_PROBES)
    if (end >= len(lines) or lines[start - 1] != "PASS: planted render fault caught"
            or lines[end] != "PASS: debugger UI oracle" or lines.count(lines[end]) != 1
            or "PASS: Blargg CI gate" not in lines[:start]):
        return False
    for i, (panel, name) in enumerate(UI_PROBES):
        probe, caught = lines[start + 2 * i:start + 2 * i + 2]
        prefix = f"FAIL: (plant probe, must fail) — {panel} diverge (first: "
        if not probe.startswith(prefix) or not probe.endswith(")") or caught != f"PASS: planted {name} fault caught":
            return False
    return True


def primary_passed(lines):
    """DMG's CI gate runs eleven individual instruction ROMs and four timing ROMs."""
    seen = set()
    for line in lines:
        if line.startswith("ok: rom="):
            match = ROM.fullmatch(line)
            if not match:
                return False
            label, budget, rss = match.groups()
            if label in seen or bool(budget) != (label in INDIVIDUAL) or int(rss) > 65536:
                return False
            seen.add(label)
    summaries = [s for s in lines if s.startswith("Blargg CI gate: passed=")]
    return (seen == INDIVIDUAL | TIMING and len(summaries) == 1
            and re.fullmatch(r"Blargg CI gate: passed=15/15 wall=[0-9]+\.[0-9]s", summaries[0])
            and lines.count("PASS: Blargg CI gate") == 1 and ui_probes_passed(lines))


def aggregate_passed(lines):
    # Match the entire suite result, including agreement between the ROM
    # measurement and totals. A marker or a second result cannot stand in.
    result = re.fullmatch(
        r"Blargg CPU instruction suite: mode=aggregate only=<all> aggregate_cycles=260000000 "
        r"aggregate_timeout=3600s individual_cycles=120000000 individual_timeout=700s max_rss=65536KB\n"
        r"ok: rom=cpu_instrs budget=260000000 cycles=([1-9][0-9]*) rss_kb=([1-9][0-9]{0,4})\n"
        r"PASS: Blargg CPU instruction suite\n"
        r"Mode: +aggregate\nROMs run: +1\nTotal cycles: +\1\nPeak RSS: +\2 KB",
        "\n".join(lines).strip("\n"))
    return result is not None and int(result.group(2)) <= 65536


def check(path, primary_only):
    lines = path.read_bytes().decode("utf-8", "surrogateescape").split("\n")
    if not lines[-1]:
        lines.pop()
    skips = [s for s in lines if SKIP.match(s)]
    markers = [i for i, s in enumerate(lines) if s.startswith("CA-DMG ")]
    # The harness appends a boundary after *every* DMG command, including
    # failures. A boundary printed by a consumer is always one too many.
    last = len(lines) - 1
    if not skips and not primary_only:
        if not markers or (markers == [last] and lines[last].startswith("CA-DMG primary ")):
            print("0|")
            return 0
    if len(skips) == 1 and OMITTED.fullmatch(skips[0]) and markers:
        end = markers[0]
        primary = re.fullmatch(r"CA-DMG primary rc=0 cand_ok=([0-9]{1,12})", lines[end])
        if (primary and int(primary.group(1)) >= 15 and skips[0] in lines[:end]
                and primary_passed(lines[:end])):
            if primary_only:
                return 0 if markers == [last] else 1
            if (markers == [end, last] and lines[last] == "CA-DMG aggregate rc=0 rom_call=ok"
                    and aggregate_passed(lines[end + 1:last])):
                print("1|")
                return 0
    if not primary_only:
        print(f"{len(skips)}|skips:{len(skips)}" if skips else "0|skip-accounting:invalid-dmg-receipt")
    return 1


if __name__ == "__main__":
    sys.exit(check(Path(sys.argv[1]), sys.argv[2:] == ["--primary"]))
