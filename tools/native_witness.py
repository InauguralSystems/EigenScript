#!/usr/bin/env python3
"""Shared native-tier witness from EIGS_JIT_HOT and EIGS_DUMP_BC."""
from __future__ import annotations

from dataclasses import dataclass
import re


@dataclass(frozen=True)
class NativeWitness:
    witnessed: bool
    detail: str
    at: int
    back_edge: int
    back_edge_exits: int
    ops: dict[int, tuple[str, str]]
    hot: dict[str, str]


def hot_row(function, hot):
    """Read named columns. Only saved headerless captures need a fixed schema."""
    legacy = "chunk exec jit pct adv len nat% bked osr oadv oent stop oslots ocomp ofull".split()
    header = None
    for line in hot.splitlines():
        fields = line.split()
        if "chunk" in fields and "bked" in fields:
            header = fields
        elif header and len(fields) == len(header) and fields[header.index("chunk")] == function:
            if len(set(header)) != len(header) or not set(legacy[:12]) <= set(header):
                raise ValueError("bad EIGS_JIT_HOT header")
            return dict(zip(header, fields))
        elif header is None and fields[:1] == [function] and len(fields) in (12, 15):
            return dict(zip(legacy, fields))
    raise ValueError(f"no EIGS_JIT_HOT row for {function}")


def native_witness(tier: str, function: str, dump: str, hot: str, *, require_complete=False) -> NativeWitness:
    """Prove the named function's JIT/OSR thunk exited past its sole loop.

    Raises ValueError when the diagnostics do not contain exactly the shape
    needed by the predicate. The frozen calibration scorer uses the original
    four-argument API and grades historical captures by their final exit.
    Live consumers require complete evidence. A present counter always binds.
    """
    hrow = hot_row(function, hot)
    section = re.search(rf"^=== [^\n]*\({re.escape(function)}, [^\n]*\n"
                        r"((?:\d{4,} [^\n]*\n?)*)", dump, re.M)
    ops = ({int(offset): (opcode, argument) for offset, opcode, argument in
            re.findall(r"^(\d{4,}) \[L\d+\] (\S+) *(\S*)", section.group(1), re.M)}
           if section else {})
    back_edges = [offset for offset, (opcode, _argument) in ops.items()
                  if opcode == "JUMP_BACK"]
    if len(back_edges) != 1:
        raise ValueError(f"no EIGS_JIT_HOT row for {function}, or not exactly one loop "
                         "in its EIGS_DUMP_BC listing; cannot witness the tier")
    back_edge = back_edges[0]
    try:
        back_edge_exits = int(hrow["bked"])
        if tier == "jit":
            advance = hrow["adv"] if hrow["jit"] == "yes" else "-1"
            at = int(hrow["len"]) if advance == "RET" else int(advance) if advance.isdigit() else -1
            witnessed = at > back_edge and back_edge_exits == 0
        elif tier == "osr":
            head = back_edge + 3 - int(ops[back_edge][1])
            at = (int(hrow["oent"]) + int(hrow["oadv"])
                  if hrow["osr"] == "yes" and int(hrow["oent"]) == head else -1)
            # Exactly one loop means there is only one possible OSR slot.
            complete = hrow.get("oshort") == "0" and hrow.get("oslots") == "1"
            historical = "oshort" not in hrow and not require_complete
            witnessed = at > back_edge and (complete or historical)
        else:
            raise ValueError(f"unsupported native tier {tier!r}")
    except (KeyError, ValueError) as error:
        raise ValueError(f"malformed EIGS_JIT_HOT/bytecode row for {function}: {error}") from error
    stop = (f"{ops[at][0]}@{at}" if at in ops else
            f"the end of {function} ({at})" if at >= 0 else "no thunk")
    if witnessed:
        detail = f"exits at {stop}, past the back-edge at {back_edge}"
    elif tier == "osr" and at > back_edge:
        detail = f"final exit at {stop}, short exits={hrow.get('oshort', 'unknown')}"
    else:
        detail = f"stops at {stop} (bked={back_edge_exits}), before the back-edge at {back_edge}"
    return NativeWitness(witnessed, detail, at, back_edge, back_edge_exits, ops, hrow)


def _selftest() -> None:
    dump = """=== fixture (run_row, test)
1000 [L1] CONSTANT 0
1003 [L2] JUMP_BACK 3
1020 [L3] RETURN
"""
    for row in (
        # Saved slot aggregates: the oslots/ocomp/ofull aggregates append three fields.
        "run_row 1 yes 100.0% RET 1020 100.0% 0 no 0 0 RETURN 1 1 0",
        # Saved pre-#1606 diagnostics remain valid evidence.
        "run_row 1 yes 100.0% RET 1020 100.0% 0 no 0 0 RETURN",
    ):
        proof = native_witness("jit", "run_row", dump, row)
        assert proof.witnessed, proof.detail
        assert proof.at == 1020, proof.at
    header = "chunk exec jit pct adv len nat% bked osr oent oadv stop oslots ocomp ofull oshort"
    row = "run_row 1 ? 100% 0 1020 0% 2 yes 1003 17 RETURN 1 1 0"
    for count in ("0", "1", "4294967295"):
        proof = native_witness("osr", "run_row", dump, f"{header}\n{row} {count}")
        assert proof.witnessed == (count == "0"), proof.detail
    saved = header[:-7] + "\n" + row
    assert native_witness("osr", "run_row", dump, saved).witnessed
    assert not native_witness("osr", "run_row", dump, saved, require_complete=True).witnessed
    try:
        native_witness("unregistered", "run_row", dump, header + "\n" + row + " 0")
    except ValueError as error:
        assert "unsupported native tier" in str(error)
    else:
        raise AssertionError("accepted an unregistered tier")
    print("PASS: native witness accepts 15-field rows and legacy 12-field rows")


if __name__ == "__main__":
    import sys
    if sys.argv[1:] == ["--selftest"]:
        _selftest()
    else:
        sys.exit("usage: native_witness.py --selftest (otherwise import it)")
