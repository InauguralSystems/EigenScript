"""Generate a descriptor probe for each binding reader in EIGS_OPCODES."""
from pathlib import Path
import sys
import re

header = (Path(__file__).resolve().parents[1] / "src/vm.h").read_text()
table = header.split("#define EIGS_OPCODES(X)", 1)[1].split("typedef enum", 1)[0]
rows = [line.strip().split("(", 1)[1].split(")")[0].replace(" ", "").split(",")
        for line in table.splitlines() if line.strip().startswith("X(")]
op = {row[0]: i for i, row in enumerate(rows)}
if len(rows) != table.count("X(") or not any(row[1] == "READS" for row in rows):
    raise ValueError("incomplete opcode table")

# Call a nested chunk with enough straight-line work to compile even
# when the reader itself ends the native prefix.
call = [op["CLOSURE"], 0, 0, op["CALL"], 0, 0, op["RETURN"]]


def descriptor(code, label="forced"):
    body = [op["NUM_ONE"], op["POP"]] * 3 + code + [op["RETURN_NULL"]]
    return f'[1, {call}, [], [[{body}, ["x"], [], 0, "reader_{label}", ["local_x"]]]]'


# No compiled question selects x. A question about y opens the observer gate.
print("""y is 1.0
assert of ((report of y) != null)
x is 8.0  # lint: allow W001
x is 4.0
x is 2.0
x is 1.0
x is 0.5""")
if "--force" in sys.argv:
    code = [op["OBSERVE_VALUE_NAME"], 0, 0, op["RETURN"]]
    print(f'assert of ((vm_run_bytecode of {descriptor(code)}) == ["improving", 0.5, -0.5, -1.0])')

expected = set()
for name, obs, a, b, c in rows:
    if obs != "READS":
        continue
    # Loop guards read loop state. The bare predicate addresses only the last
    # observed binding, covered separately by test_desc_unrecorded_read.eigs.
    if name in {"LOOP_STALL_CHECK", "LOOP_STALL_NAMED", "PREDICATE"}:
        continue
    slot = name.endswith("_SLOT")
    if "--force" in sys.argv and not slot:
        continue
    target = "slot" if slot else "x"
    operands = [field for field in (a, b, c) if field != "NONE"]
    binding = "RAW16" if slot else "NAME16"
    if operands not in ([binding], ["RAW16", binding]):
        raise ValueError(f"need a descriptor for {name}")
    for kind in ([3, 4, 5] if name.startswith("INTERROGATE_") else [4]):
        label = f"{name}_{kind}"
        expected.add("reader_" + label)
        code = []
        if name == "INTERROGATE_NAMED":
            code = [op["GET_NAME"], 0, 0]
        elif name in {"INTERROGATE_NAMED_AT", "INTERROGATE_NAMED_WHEN"}:
            code = [op["NUM_ONE"]]
        code.append(op[name])
        if len(operands) == 2:
            code.extend([kind, 0])
        code.extend([0, 0, op["RETURN"]])
        print(f"""caught is ""
try:
    vm_run_bytecode of {descriptor(code, label)}
catch e:
    if e.kind == "value":
        caught is e.message
assert of [(index_of of [caught, "observer state of {target} is unrecorded"]) >= 0, "{name} {kind}: " + caught]""")
        if slot:
            print('assert of [(index_of of [caught, "EIGS_OBS_FORCE"]) < 0, "empty slot advice"]')
print('print of "DESCRIPTOR_READERS_PASS"')


if "--check-jit" in sys.argv:
    compiled = set(re.findall(r"^\[jit\] compiled (reader_\w+): entry=0 ", sys.stdin.read(), re.M))
    if not expected or expected - compiled:
        sys.exit(f"missing compiled readers: {sorted(expected - compiled)}")
