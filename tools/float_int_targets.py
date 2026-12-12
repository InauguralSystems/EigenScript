#!/usr/bin/env python3
"""Measure which units and JSON ASTs a real build supplies (#2644).

Run after a successful build with tools/float_int_capture.sh sourced.
Pass --check-emcc on Pages to enforce the wasm32 census.
"""
from __future__ import annotations

from collections import Counter, defaultdict
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
from time import monotonic

from float_int_census import ROOT, census, compiler_long_bits, make_value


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


def report(groups, *, require_wasm32=False):
    total = analyzed = skipped = core = outside = 0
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
            if require_wasm32 and bits != 32:
                raise ValueError(f"expected wasm32 long_bits=32, got {bits}")
            n, sites, helpers = census(sorted(units), compile_unit=compile_unit, target_long_bits=bits)
            if n != len(units):
                raise ValueError(f"expected {len(units)} JSON units, got {n}")
            analyzed += n
            core += len(helpers)
            outside += len(sites)
            print(f"  JSON units={n} outside={len(sites)} core={len(helpers)}"
                  f" long_bits={bits} elapsed={monotonic()-start:.2f}s")
            for site in sites:
                print("  outside:", json.dumps(site, sort_keys=True))
        except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as error:
            print(f"  incomplete after {monotonic()-start:.2f}s: {error}")
    print(f"float-int-target: inputs={total} inventory-only={skipped} JSON={analyzed}"
          f" incomplete={total-skipped-analyzed}")
    if require_wasm32:
        print(f"float-int-emcc: units={analyzed}/{total} core={core} outside={outside}")
    return analyzed == total and core > 0 and outside == 0


def check_emcc(groups):
    """Compare the trace to web/build.sh's source contract, then replay its actual flags."""
    try:
        if not groups or any(tool != "emcc" or not units
                             for (_, tool, _), units in groups.items()):
            raise ValueError("expected only nonempty emcc compile groups")
        expected = Counter((ROOT / f).resolve() for f in make_value("EMBED_SOURCES").split()
                           if f.endswith(".c"))
        if not expected:
            raise ValueError("no C inputs from print-EMBED_SOURCES")
        expected[ROOT / "web/eigs_wasm.c"] += 1
        actual = Counter(unit for units in groups.values() for unit in units)
        if actual != expected:
            raise ValueError(f"input mismatch: missing={expected-actual} extra={actual-expected}")
        return report(groups, require_wasm32=True)
    except (OSError, RuntimeError, ValueError) as error:
        print(f"float-int-emcc: {error}", file=sys.stderr)
        return False


if __name__ == "__main__":
    if sys.argv[1:] not in ([], ["--check-emcc"]):
        sys.exit("usage: float_int_targets.py [--check-emcc]")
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
    if sys.argv[1:]:
        if not check_emcc(groups):
            sys.exit("float-int-emcc: FAIL: require complete coverage, core > 0 and outside=0")
    else:
        report(groups)
    print(f"float-int-target: probe={monotonic()-start:.2f}s")
