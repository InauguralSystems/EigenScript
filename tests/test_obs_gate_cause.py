"""#3416: attribute the first observer gate decision without changing it."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from sanitizer_diagnostic import hard_diagnostic


def invoke(*args, stdin=None, stats="1", **settings):
    env = {k: v for k, v in os.environ.items() if not k.startswith("EIGS_")}
    env.update(EIGS_OBS_GATE_STATS=stats, **settings)
    p = subprocess.run([sys.argv[1], *args], input=stdin, env=env, text=True,
                       capture_output=True, timeout=15)
    output = p.stdout + "\n" + p.stderr
    if hard_diagnostic(output) or p.returncode != 0:
        raise SystemExit(f"eigenscript exited {p.returncode}:\n{output}")
    return p.stdout, p.stderr


def run(source, **settings):
    path.write_text(source)
    return invoke(path, **settings)


def cause(stderr, *parts):
    lines = [s for s in stderr.splitlines() if s.startswith("obs-gate-cause: ")]
    assert len(lines) == 1, stderr
    for part in parts:
        assert part in lines[0], (part, lines[0])


with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp) / "demo.eigs"
    parts = path.with_name("parts.eigs")
    parts.write_text("""define settle(x) as:
    x.done is true
    return x

define label(x) as:
    if stable of x:
        return "steady"
    return "moving"
""")
    demo = 'load_file of "parts.eigs"\nprint of 42\n'
    out, err = run(demo)
    assert out == "42\n", out
    cause(err, "stable", "parts.eigs line 6")
    verdicts = [s for s in err.splitlines() if s.startswith("obs-gate: observed ")]
    assert [s.split("/")[-1] for s in verdicts] == ["demo.eigs", "parts.eigs"], err
    for stats in ("", "0"):
        out, err = run(demo, stats=stats)
        assert out == "42\n" and "obs-gate" not in err, err

    out, err = run('print of "stable"\n# report of x\n')
    assert "obs-gate-cause" not in err and "obs-gate: unobserved " in err, err
    assert "obs-gate: observe-calls 0" in err, err
    cause(run("print of 1\n", EIGS_OBS_FORCE="1")[1], "EIGS_OBS_FORCE", "demo.eigs")
    for expr, word in [
        ("stable of x", "stable"), ("prev of x", "prev"), ("what is x", "what"),
        ("report of x", "report"), ("trajectory of x", "trajectory"),
        ("observe of x", "observe"), ("report_value of x", "report_value"),
        ("classify", "classify"),
    ]:
        program = f"\ndefine unused(x) as:\n    return {expr}\nprint of 1\n"
        cause(run(program)[1], word, "demo.eigs line 3")
        parts.write_text(program)
        cause(run(demo)[1], word, "parts.eigs line 3")
    parts.write_text('# stable\n\ndefine hidden(x) as:\n    return f"result {stable of x}"\n')
    cause(run(demo)[1], "stable", "parts.eigs line 4")
    indirect = '\ndefine hidden(p) as:\n    return load_file of p\n'
    cause(run(indirect)[1], "load_file", "literal", "demo.eigs line 3")
    parts.write_text(indirect)
    cause(run(demo)[1], "load_file", "literal", "parts.eigs line 3")
    # These files are scanned but never executed. Source that the eager
    # scanner cannot classify still has a useful location.
    optional = 'define unused() as:\n    load_file of "parts.eigs"\n'
    for text, reason in [
        ('import 7', "unrecognized import"),
        ('"broken\n', "unterminated string"),
        ('f"broken\n', "unterminated f-string"),
        ('f"broken {x', "unreadable interpolation"),
        ('load_file of "sub\\path.eigs"', "simple literal path"),
    ]:
        parts.write_text("# optional\n\n" + text)
        cause(run(optional)[1], reason, "parts.eigs line 3")
    parts.write_text('print of 1\n')
    line = '    load_file of "parts.eigs"\n'
    loads = 'define unused() as:\n' + 64 * line
    assert "obs-gate-cause" not in run(loads)[1]
    cause(run(loads + line)[1], "64", "parts.eigs", "demo.eigs line 66")
    child = path.with_name("child.eigs")
    child.write_text("#" * (1024 * 1024))
    parts.write_text('define unused() as:\n    load_file of "child.eigs"\n')
    cause(run(demo)[1], "1 MiB", "child.eigs", "parts.eigs line 2")
    child.write_text("#" * (8 * 1024 * 1024 + 1))
    cause(run(demo)[1], "8 MiB", "child.eigs", "parts.eigs line 2")
    child.unlink()
    cause(run(demo)[1], "unresolved", "child.eigs", "parts.eigs line 2")

    # The scanner stops at the first reason even if the target will
    # compile again at run time or contains another reader.
    parts.write_text('define hidden(x) as:\n    return stable of x\n')
    cause(run('value is 3\nprint of (report of value)\n' + demo)[1],
          "report", "demo.eigs line 2")
    parts.write_text('define hidden(x) as:\n    return f"answer {f"{prev of x}"}"\n')
    cause(run(demo)[1], "prev", "parts.eigs line 2")
    # #3336: compare the same code in the host and both literal load forms.
    fields = ("converged stable improving oscillating diverging equilibrium chaotic "
              "observe report report_value trajectory classify state_at "
              "get_observer_thresholds eval record_history").split()
    clean = ("define save_song(song, record_history) as:\n    return record_history\n"
             "define fields(x) as:\n    return [" +
             ", ".join("x." + name for name in fields) + "]\n")
    parts.write_text(clean)
    for host in (clean, 'load_file of "parts.eigs"\n', "import parts\n"):
        out, err = run(host + "x is 42\nprint of x\n")
        assert out == "42\n" and "obs-gate: unobserved " in err, err
        assert "obs-gate-cause" not in err and "obs-gate: observe-calls 0" in err, err

    # A field or parameter must not mask a subsequent reader, including
    # reads from an interpolation or after leaving the parameter's scope.
    for expr, word in [
        ("report of x", "report"), ("stable of x", "stable"),
        ('f"{stable of x}"', "stable"), ('f"{report of x}"', "report"),
        ("record_history of [1]", "record_history"),
    ]:
        parts.write_text(clean + "x is 1\nx is 2\nprint of (" + expr + ")\n")
        for host in (demo, "import parts\n"):
            out, err = run(host)
            cause(err, word, "parts.eigs line 7")
            assert out == run(host, EIGS_OBS_FORCE="1")[0], (expr, out)
    for word in ("observe", "trajectory"):
        for call in (f"{word} of x", f"x |> {word}"):
            parts.write_text(f"define read({word}, x) as:\n    return {call}\n")
            cause(run(demo)[1], word, "parts.eigs line 2")
    # A signature with a default can itself read the observer. In a nested
    # function a reference to an outer parameter is a name load, not a slot.
    for src, word, lineno in [
        ("define f(x is record_history) as:\n    return x\n", "record_history", 1),
        ("define f(eval) as:\n    define g(x) as:\n        return eval\n    return g\n",
         "eval", 3),
        ("define f(eval) as:\n    return (x) => eval\n", "eval", 2),
        ("define f(eval) as:\n    return [eval for eval in [1, 2]]\n", "eval", 2),
        ("define f(eval) as:\n    try:\n        throw of 1\n    catch eval:\n        return eval\n",
         "eval", 4),
        ("x is 1.\nrecord_history of 1\n", "record_history", 2),
    ]:
        parts.write_text(src)
        cause(run(demo)[1], word, f"parts.eigs line {lineno}")

    # A trailing decimal point must leave the comprehension binder visible.
    # Put an assignment before the load so a late gate decision is observable.
    for loader in ('load_file of "parts.eigs"', "import parts"):
        host = "x is 42\n" + loader + "\n"
        parts.write_text("define f(eval) as:\n"
                         "    return [eval + 1. for eval in [1, 2]]\n"
                         "print of (f of 99)\n")
        out, err = run(host)
        assert out == run(host, EIGS_OBS_FORCE="1")[0] == "[2.0, 3.0]\n", out
        cause(err, "eval", "parts.eigs line 2")

        # A digit at the end of an identifier still permits a multiline field.
        parts.write_text("define f(cell1) as:\n"
                         "    return (cell1.\n            stable)\n"
                         'print of (f of {"stable": 7})\n')
        out, err = run(host)
        assert out == "7\n" and "obs-gate: unobserved " in err, (out, err)
        assert "obs-gate-cause" not in err and "obs-gate: observe-calls 0" in err, err

    parts.write_text('define f(x, # comment\n         record_history) as:\n'
                     '    return (\nf"{record_history} {x.stable}"\n    )\n')
    assert "obs-gate-cause" not in run(demo)[1]

    parts.write_text('define hidden(x) as:\n    return x.what\n')
    assert "obs-gate-cause" not in run(demo)[1]
    parts.write_text('define unused() as:\n' + line * 64)
    cause(run(demo)[1], "64", "parts.eigs line 65")
    parts.write_text('define hidden(x) as:\n    return report of x\n')
    cause(run("import parts\n")[1], "report", "parts.eigs line 2")
    tape = str(path.with_suffix(".tape"))
    for settings in ({"EIGS_TRACE": tape}, {"EIGS_REPLAY": tape}):
        cause(run(demo, **settings)[1], "trace or replay", "parts.eigs", "demo.eigs line 1")

    # A runtime request may come after the last compile verdict.
    descriptor = "[1, [0,0,0,40], [7]]"
    for expr, reason in [
        (f"vm_run_bytecode of {descriptor}", "vm_run_bytecode"),
        (f"sandbox_run of [{descriptor}, 1000]", "sandbox_run descriptor"),
        ('sandbox_run of ["return 42", 1000, 2000000, 10000]', "sandbox_run source"),
    ]:
        out, err = run(f"\n{expr}\n{expr}\nprint of 1\n")
        assert out == "1\n" and "obs-gate: unobserved " in err, err
        cause(err, reason, "demo.eigs line 2")

    _, err = invoke(stdin="print of 1\nprint of 2\n")
    cause(err, "REPL", "<stdin> line 1")
