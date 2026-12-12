#!/usr/bin/env python3
"""Measure which units and JSON ASTs a real build supplies (#2644).

Run after a successful build with tools/float_int_capture.sh sourced.
Measurements report capability, not policy violations.
"""
from __future__ import annotations

from collections import defaultdict
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
from time import monotonic

from float_int_census import ROOT, census, compiler_long_bits


def profiles(directory):
    """Group like compiles. Discard only build outputs and link inputs."""
    groups = defaultdict(list)
    for log in sorted(directory.glob("argv.*")):
        fields = log.read_bytes().decode().split("\0")
        if len(fields) < 4 or fields[-1] != "" or fields[2] != str(len(fields) - 4):
            raise ValueError(f"{log.name}: truncated compiler arguments")
        cwd, tool, _, *args = fields[:-1]
        if not Path(cwd).is_absolute() or tool not in ("clang", "cc", "gcc", "musl-gcc", "emcc", "python3"):
            raise ValueError(f"{log.name}: invalid compiler or working directory")
        if tool == "python3" and args[:3] != ["-m", "ziglang", "cc"]:
            raise ValueError(f"{log.name}: expected python3 -m ziglang cc")
        cwd = str(Path(cwd).resolve())
        flags, files = [], []
        words = iter(args)
        for arg in words:
            if arg in ("-E", "-MM", "-M"):
                files = []
                break
            if arg in ("-o", "-MF", "-MT", "-MQ", "-D", "-U", "-I", "-include",
                       "-isystem", "-imacros", "-iquote", "-isysroot", "-target", "-Xclang"):
                value = next(words, None)
                if value is None:
                    raise ValueError(f"{log.name}: missing argument for {arg}")
                if arg not in ("-o", "-MF", "-MT", "-MQ"):
                    flags.extend((arg, value))
            elif arg.startswith("@"):
                raise ValueError("response file unsupported: " + arg)
            elif not arg.startswith("-") and arg.endswith(".c"):
                files.append((Path(cwd) / arg).resolve())
            elif (arg not in ("-c", "-MMD", "-MD", "-MP", "-lm", "-lpthread", "-ldl")
                  and (arg.startswith("-") or not arg.endswith(".o"))):
                flags.append(arg)
        if files:
            groups[(cwd, tool, tuple(flags))].extend(files)
    return groups


def ast_command(tool, flags, unit, cwd):
    if tool != "python3":
        return [tool, *flags, "-Xclang", "-ast-dump=json", "-fsyntax-only", str(unit)]
    # zig cc 0.17.0 emits the JSON but then tries to rename a missing
    # object file. Ask the same driver for its actual frontend command.
    p = subprocess.run([tool, *flags, "-c", "-###", str(unit)], cwd=cwd,
                       text=True, capture_output=True, timeout=30)
    commands = [shlex.split(line) for line in p.stderr.splitlines() if '"-cc1"' in line]
    if p.returncode or len(commands) != 1:
        raise ValueError("zig did not identify one frontend: " + p.stderr[-300:])
    cmd = commands[0]
    if cmd[1:2] != ["-cc1"] or cmd[-1] != str(unit):
        raise ValueError("unexpected zig frontend command")
    cmd[cmd.index("-emit-obj")] = "-ast-dump=json"
    i = cmd.index("-o")
    del cmd[i:i+2]
    return cmd


def report(groups):
    total = analyzed = skipped = 0
    for (cwd, tool, flags), units in sorted(groups.items()):
        total += len(units)
        print(f"float-int-target: cwd={Path(cwd).relative_to(ROOT)} "
              f"command={shlex.join([tool, *flags])} units={len(units)}")
        print("  inputs:", " ".join(str(u.relative_to(ROOT)) for u in sorted(units)), flush=True)
        if tool in ("gcc", "musl-gcc", "cc"):
            print("  inventory only (no Clang JSON claim)")
            skipped += len(units)
            continue
        start = monotonic()
        try:
            def compile_unit(unit):
                cmd = ast_command(tool, flags, unit, cwd)
                return subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=60)

            bits = compiler_long_bits(tool, flags, cwd)
            n, sites, helpers = census(sorted(units), compile_unit=compile_unit, target_long_bits=bits)
            analyzed += n
            print(f"  JSON units={n} outside={len(sites)} core={len(helpers)}"
                  f" long_bits={bits} elapsed={monotonic()-start:.2f}s")
            for site in sites:
                print("  outside:", json.dumps(site, sort_keys=True))
        except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
            print(f"  incomplete after {monotonic()-start:.2f}s: {error}")
    print(f"float-int-target: inputs={total} inventory-only={skipped} JSON={analyzed}"
          f" incomplete={total-skipped-analyzed}")


if __name__ == "__main__":
    if "FLOAT_INT_TRACE" not in os.environ:
        sys.exit("source tools/float_int_capture.sh before the build")
    trace = Path(os.environ["FLOAT_INT_TRACE"])
    try:
        groups = profiles(trace)
    except ValueError as error:
        sys.exit(f"float-int-target: {error}")
    if not groups:
        sys.exit("float-int-target: no C inputs recorded")
    # The original compiler guard must count only the build. Replay still
    # goes through the guard, but cannot satisfy the job's activity check.
    if "CC_GUARD_LOG" in os.environ:
        os.environ["CC_GUARD_LOG"] = str(trace / "replay-guard.log")
    start = monotonic()
    report(groups)
    print(f"float-int-target: probe={monotonic()-start:.2f}s")
