"""Exercise the checked emitter at two successive ops of the local smoke fixture."""
import os
from pathlib import Path
import shlex
import signal
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "src"
# Insert after the per-op reset, before any op reserves its patch slots.
SITE = "        int skip_post_op_advance = 0;\n"


def plant(table, slots, accessor, member, empty):
    reserve = f"if (!jit_reserve(&{table}, 2)) exit(2);"
    slot = f"{accessor}(&{table}, &{slots})"
    take = f"(void){slot};"
    return f"""
#ifdef DIRECT_{table}
    {slots}.{member}[0] = {slots}.{member}[1];
#endif
    if (strcmp(getenv("PLANT_TABLE"), "{table}") == 0) {{
        const char *mode = getenv("PLANT_MODE");
        if (i == 0 && op == OP_NULL) {{
            if (strcmp(mode, "valid") == 0) {table}.capacity = 2;
            {reserve}
            *{slot} = {empty};
            if (strcmp(mode, "capacity") == 0) {{
                /* Simulate a smaller logical capacity than the reservation;
                 * index 1 is physically present even if the check fails. */
                {table}.capacity = 1;
                {take}
                exit(2);
            }}
            if (strcmp(mode, "stale") != 0) {{
                {take}
                if (strcmp(mode, "valid") == 0) exit(0);
                {take}
                exit(2);
            }}
        }}
        if (i == 1 && op == OP_POP && strcmp(mode, "stale") == 0) {{
            {take}
            exit(2);
        }}
    }}
"""


def run():
    source = (SRC / "jit.c").read_text()
    if source.count(SITE) != 1:
        raise SystemExit("Expected one emitter opcode dispatch site")
    tables = [
        ("bail_table", "bail_patches", "jit_bail_slot", "jit_bail_entries", "NULL"),
        ("pending_table", "pending", "jit_pending_slot", "jit_pending_entries",
         "(JitPendingPatch){.target = -1}"),
    ]
    probes = "".join(plant(*row) for row in tables)
    flags = (ROOT / "tools/werror_flags.txt").read_text().split()
    cc = [*shlex.split(os.environ.get("CC", "cc")), *flags,
          "-DEIGS_JIT_CHECKED", "-I", str(SRC)]
    with tempfile.TemporaryDirectory(prefix="jit-patch-controls-") as temp:
        path = Path(temp) / "jit.c"
        path.write_text(source.replace(SITE, SITE + probes))
        binary = Path(temp) / "plant"
        subprocess.run([*cc, "-O1", str(path), str(SRC / "jit_checked.c"),
                        str(SRC / "jit_smoke.c"), "-lm", "-o", str(binary)], check=True)
        for table, slots, _, member, _ in tables:
            result = subprocess.run([*cc, "-fsyntax-only", f"-DDIRECT_{table}", str(path)],
                                    text=True, capture_output=True)
            if result.returncode == 0 or not any(
                "poison" in line and member in line for line in result.stderr.splitlines()
            ):
                raise SystemExit(f"FAIL: direct {table} access: rc={result.returncode}\n{result.stderr}")
            print(f"PASS: compiler refused direct {table} access")
            expected = {"valid": None, "excess": (2, 2, 256), "capacity": (1, 2, 1),
                        "stale": (1, 1, 256)}
            for mode, bounds in expected.items():
                env = dict(os.environ, PLANT_TABLE=table, PLANT_MODE=mode)
                result = subprocess.run([str(binary), "--checked-local-plant"], env=env,
                                        cwd=temp, text=True, capture_output=True)
                status = 0 if bounds is None else -signal.SIGABRT
                diagnostic = "" if bounds is None else (
                    f"EIGS_JIT_CHECKED: {slots} count={bounds[0]} "
                    f"limit={bounds[1]} capacity={bounds[2]}\n")
                if result.returncode != status or result.stderr != diagnostic:
                    raise SystemExit(f"FAIL: {table} {mode}: rc={result.returncode}\n{result.stderr}")
                print(f"PASS: {table} {mode} rc={result.returncode} {diagnostic.strip()}")


if __name__ == "__main__":
    run()
