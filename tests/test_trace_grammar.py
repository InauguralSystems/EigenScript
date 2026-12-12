"""#1688/#2334: mutate complete writer output, never an already cut tape."""

import os
from pathlib import Path
import subprocess
import sys

OBSERVER = (
    b"O 0 cfg 0.001 0.01 4 0.001",
    b"O 0 win x 4",
    b"O 0 cfgx 0.001 0.01 4 0.001",
    b"O 0  cfg 0.001 0.01 4 0.001",
    b"O 0 foo 1 2 3",
    b"O 0 win x",
    b"O 0 win x 4294967300",
    b"O 0 win x 8abc",
    b"O 0 cfg 0.001 0.01 +4 0.001",
    b"O 0 cfg 0.001 inf 4 0.001",
)


def insert(tape, line):
    header, association, rest = tape.split(b"\n", 2)
    if not association.startswith(b"B ") or not tape.endswith(b"\nE\n"):
        raise ValueError("missing association or terminator in control")
    return b"\n".join((header, association, line, rest))


def descriptor_tape(binary, tmp, env):
    # A descriptor can name a chunk and a binding with arbitrary strings.
    # Store 3 in that binding, then return 3, for each spelling.
    names = [("", b"%00"), (r"a b=%\nc", b"a%20b%3D%25%0Ac")]
    script = tmp / "names.eigs"
    script.write_text("".join(
        f'print of (vm_run_bytecode of [1, [0,0,0,26,1,0,35,0,0,0,40], '
        f'[3, "{name}"], [], 0, "{name}", []])\n' for name, _ in names))
    path = tmp / "names.tape"
    result = subprocess.run([binary, script], env=dict(env, EIGS_TRACE=str(path)),
                            capture_output=True, timeout=20)
    if result.returncode or result.stderr or result.stdout != b"3\n3\n":
        raise ValueError(f"descriptor recording failed: {result}")
    tape = path.read_bytes()
    for _, encoded in names:
        if b"\nS 0 " + encoded + b" " not in tape or b"\nA 0 " + encoded + b"=3\n" not in tape:
            raise ValueError(f"wrong descriptor names: {tape!r}")
    return tape, script, result.stdout


def utf8_tape(binary, tmp, env):
    # Lean's writer keeps each UTF-8 character on one physical line. The
    # opening quote counts toward the first chunk's 64 KiB byte budget.
    script = tmp / "large-read_line.eigs"
    path = tmp / "utf8.tape"
    parts = [b'"' + b'x' * 65534, 'é'.encode() + b'y' * 65531, '💡'.encode() + b'"']
    encoded = b''.join(parts)
    result = subprocess.run([binary, script], input=encoded[1:-1], capture_output=True,
                            env=dict(env, EIGS_TRACE=str(path)), timeout=20)
    tape = path.read_bytes()
    frame = b'=@%d:' % len(encoded) + b'\nC 0 '.join(parts) + b'\n'
    if result.returncode or result.stderr or result.stdout != encoded[1:-1] + b'\n' or frame not in tape:
        raise ValueError("read_line recording split a UTF-8 character or changed its value")
    return tape, script, result.stdout


def main(binary, tmp):
    env = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
    path = tmp / "grammar.tape"
    small = (tmp / "contract.tape").read_bytes()
    large = (tmp / "large-read_text.tape").read_bytes()
    if b"\nC 0 " not in large:
        raise ValueError("missing continuation in control")
    faults = [
        *OBSERVER, b"Z 0 whatever", b"A 0 x", b"N 0 random", b"A 0 x=", b"N 0 =2",
        b"S 0 <module>", b"S 0 <module> 0junk 1", b"S 0 x 1", b"S 0 x 1 +2",
        b"S 0 x 1 4294967296", b"S 0 x 0 1tail", b"S 0 x 00 1",
        b"L 0 x", b"L 0 2junk", b"L 0 +2", b"L 0 02", b"L 0 2147483648",
        b"A 00 x=2.0", b"N 00 random=0.25", b"B 1 02 3 0 local",
        b"C 0 orphan", b"N 0 random=@70000:2",
        b"A 0 a b=2", b"A 0 a\tb=2", b"A 0 x%=2", b"A 0 x%0a=2",
        b"S 0 a=b 0 3", b"S 0 %00b 0 3", b"S 0 %41 0 3", b"S 0 %ZZ 0 3",
    ]
    cases = [(line, insert(small, line), b"'" + line + b"'") for line in faults]
    cases.append((b"later session", small + insert(small, faults[0]), faults[0]))
    # Corrupt one field at a time, leaving the final E in place. The large
    # control has a real, full-sized first chunk and a final continuation.
    chunk = next(line for line in large.split(b"\n") if line.startswith(b"C 0 "))
    for label, damaged in (
        (b"padded length", large.replace(b"=@", b"=@0", 1)),
        (b"wrong stream", large.replace(chunk, b"C 1 " + chunk[4:], 1)),
        (b"short chunk", large.replace(chunk, chunk[:-1], 1)),
        # Keep the total exact but move an ASCII byte into the next chunk.
        (b"early split", large.replace(b'x\nC 0 ', b'\nC 0 x', 1)),
        (b"missing chunk", large.replace(chunk + b"\n", b"", 1)),
    ):
        cases.append((label, damaged, b"framed N value at"))
    for kind in b"VBLSANCE":
        source = large if kind in b"NC" else small
        lines = source.split(b"\n")
        idx = next(i for i, line in enumerate(lines) if line and line[0] == kind)
        prefix = lines[idx] if kind != ord('N') else b"N 0 random=0.25"
        lines[idx] = prefix + b"\0" + b"1234"
        cases.append((b"NUL in " + bytes([kind]), b"\n".join(lines), b"NUL byte"))
    controls = {
        b"valid": (small, tmp / "p_tape_contract.eigs", b"1\n"),
        b"valid C": (large, tmp / "large-read_text.eigs", (tmp / "large-read_text.rec").read_bytes()),
        b"valid names": descriptor_tape(binary, tmp, env),
        b"UTF-8 boundaries": utf8_tape(binary, tmp, env),
    }
    failed = examined = 0
    for reader in ("step", "replay"):
        for label, content, match in [(k, v[0], None) for k, v in controls.items()] + cases:
            path.write_bytes(content)
            _, script, expected = controls.get(label, controls[b"valid"])
            step = reader == "step"
            args = [binary, "--step", str(path)] if step else [binary, str(script)]
            child = subprocess.run(args, input=b"q\n", capture_output=True, timeout=20,
                                   env=env if step else dict(env, EIGS_REPLAY=str(path)))
            examined += 1
            if match:
                ok = child.returncode == 3 and not child.stdout and match in child.stderr
            else:
                ok = child.returncode == 0 and not child.stderr and (
                    b"step 1/" in child.stdout if step else child.stdout == expected)
            if not ok:
                print("FAIL:", reader, label, child.returncode, child.stderr[:160])
                failed += 1
    print(f"tape grammar: examined={examined} failures={failed}")
    return int(bool(failed))


if __name__ == "__main__":
    sys.exit(main(sys.argv[1], Path(sys.argv[2])))
