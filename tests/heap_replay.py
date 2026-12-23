"""Compare the observable heap boundary across all four execution modes."""
import json
import os
from collections import Counter
import random
import re
import subprocess
import sys
import tempfile
import textwrap
from pathlib import Path

SEED = 3139
MIB = 1 << 20


def cases():
    # Leave unreachable cycles on both sides of the failed listing.
    for pad in (196608, 131072, 163840, 0, 262144, 327680):
        yield "ls", 1500, 4 * MIB, pad, 16, "cycles"
    # Force a refusal building argv, then cross the recovery allowance
    # copying the long tail. Sweep the headroom because the runtime's initial
    # live set depends on the build. A handler loses its recovery room once the
    # heap is 64 KiB below the limit, and the caught error takes about 2 KB. A
    # recorded run and its replay that measure that error differently can only
    # disagree within those 2 KB, so the step is smaller.
    for i in range(64):
        yield "args", 4096, (4 + i % 4) * MIB, 204800 + i * 1536, 16, "pending"
    rng = random.Random(SEED)
    for i in range(54):
        for name in ("ls", "args", "read_bytes", "read_text", "random_normal", "read_bytes_buf"):
            size = rng.choice((300, 600, 900, 1500, 3000)) if name in ("ls", "args") else rng.randint(512, 4096)
            cap = rng.randint(2, 32) * MIB
            pad = rng.randrange(0, MIB + 1, 4096)
            if i == 53:
                pad = 0
            cadence = rng.choice((4, 8, 16, 32) if name in ("ls", "args") else (32, 48, 64, 96))
            if name == "args":
                size += 2500
            yield name, size, cap, pad, cadence, ("handler", "after", "nested")[i % 3]


def program(expr, cap, pad, cadence, where):
    # Keep large caps affordable while varying the distance to the first refusal.
    ballast = cap - 2 * MIB
    if where == "pending":
        ballast = cap - pad
        pad = 0
    elif expr == "args of null":
        ballast = cap - pad - 500000 - (pad % 100000)
    elif where != "cycles":
        ballast = max(0, ballast - (pad % (MIB // 2)))
    cycle = ""
    if where == "cycles":
        cycle = f'cy is ["{"c" * 512}" + (str of i)]\nappend of [cy, cy]\n'
    source = f'''ballast is buffer of {ballast // 8}
pad is buffer of {pad // 8}
xs is []
ys is []
i is 0
j is 0
try:
    loop while i < 5000:
{textwrap.indent(cycle, "        ")}        if (i % {cadence}) == 0:
            t is {expr}
        xs is append of [xs, "{'x' * 1024}" + (str of i)]
        i is i + 1
catch e:
    print of e.kind
    print of i
'''
    probe = f'''loop while j < 50000:
{textwrap.indent(cycle, "    ")}    ys is append of [ys, "{'y' * 53}" + (str of j)]
    j is j + 1
    if (j % 10) == 0:
        print of j
'''
    if where == "nested":
        return source + "    try:\n" + textwrap.indent(probe, "        ") + "    catch inner:\n        print of inner.kind\n        print of j\n"
    return source + textwrap.indent(probe, "    " if where != "after" else "")


def check(binary, script, tape, path, case):
    name, size, cap, pad, cadence, where = case
    arg = f'"{path}"'
    if name == "args":
        arg = "null"
    elif name == "random_normal":
        arg = f"[{size}, 1]"
    script.write_text(program(f"{name} of {arg}", cap, pad, cadence, where))
    cmd = [binary, str(script)]
    if name == "args":
        cmd.extend(["a" if where == "pending" else "abc"] * size)
        if where == "pending":
            cmd[-3:] = ["b" * 58000] * 3
    env = dict(os.environ, EIGS_MAX_HEAP=str(cap), EIGS_JIT_OFF="1")
    for key in ("EIGS_TRACE", "EIGS_REPLAY", "EIGS_REPLAY_STRICT"):
        env.pop(key, None)
    modes = {
        "plain": {},
        "record": {"EIGS_TRACE": str(tape)},
        "strict": {"EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "1"},
        "lenient": {"EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "0"},
    }
    for mode, extra in modes.items():
        run = subprocess.run(cmd, env={**env, **extra}, capture_output=True, timeout=30)
        result = run.returncode, run.stdout
        if mode == "plain":
            expected = result
        if (result != expected or run.returncode != int(where != "nested")
                or not run.stdout.startswith(b"limit\n")
                or b"Sanitizer" in run.stderr or b"runtime error:" in run.stderr):
            raise AssertionError((case, mode, expected[0], expected[1][-80:], run.returncode,
                                  run.stdout[-80:], run.stderr[-500:]))
    prefix = f"N 0 {name}=".encode()
    values = [line[len(prefix):] for line in tape.read_bytes().splitlines()
              if line.startswith(prefix)]
    if not values:
        raise AssertionError(("missing producer", case))
    for value in values:
        if value.startswith(b"!"):
            fields = json.loads(value[1:])
            if len(fields) != 9 or fields[:2] != ["limit", "heap cap exceeded"]:
                raise AssertionError(("unexpected raise", case, fields))
            return fields[5]
    return None


def check_rerecord(binary, root):
    script, tape, copy = root / "test.eigs", root / "run.tape", root / "copy.tape"
    script.write_text(f'print of ls of "{root / "1500"}"\n')
    env = os.environ.copy()
    for key in ("EIGS_MAX_HEAP", "EIGS_REPLAY", "EIGS_REPLAY_STRICT", "EIGS_TRACE"):
        env.pop(key, None)
    cmd = [binary, str(script)]
    record = subprocess.check_output(cmd, timeout=30, env={
        **env, "EIGS_MAX_HEAP": str(4 * MIB), "EIGS_TRACE": str(tape)})
    replay = subprocess.check_output(cmd, timeout=30, env={
        **env, "EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "1", "EIGS_TRACE": str(copy)})
    if record != replay or not copy.read_bytes().startswith(b"V 18 "):
        raise AssertionError("re-recording a capped listing must preserve v18")


def check_modules(binary, root):
    """load_file and import read a module without charging its text (#3182).

    A program that filled the heap, caught `limit` and let go loads what fits,
    and every mode agrees. Replay runs beside no module files. A text past the
    front-end stop level is refused before the read and taped as that raise.
    """
    # Long paths: a tape holds them, so replay has copies that no recording made.
    live, bare = root / ("live" * 50), root / ("bare" * 50)
    live.mkdir()
    bare.mkdir()
    for lines in (3000, 6000, 12000):
        (live / f"m{lines}.eigs").write_text("".join(f"x is {i}\n" for i in range(lines)))
    (live / "text.eigs").write_text("#" * (9 * MIB) + "\nx is 1\n")
    env = dict(os.environ, EIGS_JIT_OFF="1")
    for key in ("EIGS_TRACE", "EIGS_REPLAY", "EIGS_REPLAY_STRICT"):
        env.pop(key, None)
    tape = root / "module.tape"
    count = 0
    for name, cap, want in (("m3000", 4, "loaded"), ("m6000", 4, "loaded"), ("m12000", 4, "limit"),
                            ("m12000", 8, "loaded"), ("text", 4, "limit")):
        for site, record in ((f'load_file of "{name}.eigs"', b"N 0 load_file_source="),
                             (f"import {name}", b"N 0 import_source=")):
            source = f'''head is []
try:
    loop while true:
        head is [head, "abcdefghijklmnopqrstuvwxyz"]
catch e:
    head is null
outcome is "loaded"
try:
    {site}
catch e:
    outcome is e.kind
print of outcome
'''
            for mode, folder, extra in (
                    ("plain", live, {}),
                    ("record", live, {"EIGS_TRACE": str(tape)}),
                    ("strict", bare, {"EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "1"}),
                    ("lenient", bare, {"EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "0"})):
                (folder / "test.eigs").write_text(source)
                run = subprocess.run([binary, "test.eigs"], cwd=folder, timeout=60, capture_output=True,
                                     env={**env, "EIGS_MAX_HEAP": str(cap * MIB), **extra})
                if (run.returncode != 0 or run.stdout != f"{want}\n".encode()
                        or b"Sanitizer" in run.stderr or b"runtime error:" in run.stderr):
                    raise AssertionError((name, cap, site, mode, want, run.returncode,
                                          run.stdout[-80:], run.stderr[-500:]))
            refused = [line for line in tape.read_bytes().splitlines()
                       if line.startswith(record + b'!["limit", "heap cap exceeded",')]
            if len(refused) != (name == "text"):
                raise AssertionError(("a text is refused before the read only past the stop level",
                                      name, cap, site, refused))
            count += 1

    def recorded(source, case, cap=4 * MIB):
        seen = []
        for folder, extra in ((live, {"EIGS_TRACE": str(tape)}),
                              (bare, {"EIGS_REPLAY": str(tape), "EIGS_REPLAY_STRICT": "1"})):
            (folder / "test.eigs").write_text(source)
            if folder is bare:
                live.rename(root / "away")      # replay needs no module, nor its folder
            run = subprocess.run([binary, "test.eigs"], cwd=folder, timeout=60, capture_output=True,
                                 env={**env, "EIGS_MAX_HEAP": str(cap), **extra})
            seen.append((run.returncode, run.stdout))
        (root / "away").rename(live)
        if seen[0] != seen[1]:
            raise AssertionError(("replay moved the limit", case, seen, run.stderr[-500:]))
        return seen[0]

    # Beside enough `held`, a module fits only once the dead rings are reclaimed:
    # first because of its code, and from a little more because of its text,
    # which is asked about before it is read. Find both sizes to 8 bytes. What
    # only one of the two runs holds would shift them, and the runs would differ
    # next to them. So would the environment that a recorded call of `add` leaves,
    # if replay ran the call without one. The last buffer tells when the rings
    # were reclaimed. It needs the later rings reclaimed too, and a refusal scans
    # for cycles only once 4 MiB have been allocated since the last scan. 8 turns
    # after a scan it is refused. 11 turns after, it is refused only if the text
    # was read before it.
    big_text = "#" * 200000 + "\nx is 1\n"
    packages = live / "eigs_modules"
    package = packages / "packed"
    package.mkdir(parents=True)
    (live / "eigs.json").write_text('{"name": "app", "version": "1.0.0"}')
    # Only the recording reads a package's manifest: nothing of it may stay.
    (package / "eigs.json").write_text(json.dumps({
        "name": "packed", "version": "1.0.0", "description": "d" * 6000,
        "deps": {"a/b": {"git": "https://example.com/b"}}, "numbers": [1 << 62, 1.5],
        "requires": {"eigenscript": ">=0.1.0", "capabilities": []}}))
    for module in (live / "comment.eigs", live / "math.eigs", package / "packed.eigs"):
        module.write_text(big_text)             # math shadows the stdlib's, which warns

    def last_buffer(site, held, turns):
        return recorded(f'''define add(n) as:
    return n + 1
define leave(n) as:
    loop while n > 0:
        local ring is {{"pad": buffer of 32768}}
        ring.self is ring
        n is n - 1
leave of (add of 3)
held is buffer of {held}
{site}
held is null
leave of 4
turn is 0
loop while turn < {turns}:
    scrap is buffer of 32768
    turn is turn + 1
scrap is null
try:
    last is buffer of 437500
    print of "fits"
catch e:
    print of e.kind
''', (site, held, turns))

    points = sizes = 0

    def turning_point(run, low, high, want):
        nonlocal points, sizes
        ends = [run(low), run(high)]
        if ends != [(0, want[0]), (0, want[1])]:
            raise AssertionError(("the sizes must enclose a turning point", low, high, ends))
        points += 1
        sizes += 2
        while high - low > 1:
            middle = (low + high) // 2
            sizes += 1
            if run(middle) == ends[0]:
                low = middle
            else:
                high = middle
        return high

    big_sites = ('load_file of "comment.eigs"', "import comment", "import packed", "import math")
    for site in big_sites:
        code = turning_point(lambda held: last_buffer(site, held, 8), 312500, 362500, (b"fits\n", b"limit\n"))
        turning_point(lambda held: last_buffer(site, held, 11), code, code + 6250, (b"limit\n", b"fits\n"))
        # The least cap, to the byte. This program has no number of its own that
        # would reuse the box in which replay decodes the size of the text.
        source = f'try:\n    {site}\n    print of "fits"\ncatch e:\n    print of e.kind\n'
        turning_point(lambda cap: recorded(source, (site, cap), cap), MIB // 4, 4 * MIB, (b"limit\n", b"fits\n"))
    # Like the module's text, a manifest stops at the front end's level. The limit
    # is for what stays, so a long one takes no room from its module.
    most = []
    for name, about in (("brief", "d"), ("wordy", "d" * 900000)):
        (packages / name).mkdir()
        (packages / name / "eigs.json").write_text(json.dumps({"name": name, "description": about}))
        (packages / name / f"{name}.eigs").write_text((live / "m3000.eigs").read_text())
        most.append(turning_point(lambda held: recorded(f'''held is byte_buffer of {held}
try:
    import {name}
    print of "fits"
catch e:
    print of e.kind
''', (name, held)), 1000000, 3900000, (b"fits\n", b"limit\n")))
    if most[0] != most[1]:
        raise AssertionError(("the size of a manifest moved the limit", most))
    # A text or a file refused before it is read makes the program reclaim too.
    # The integers in this ring then go to a pool for reuse and stay in use in
    # both runs, or are freed with the refused source. The numbers that the replay
    # decodes from the recorded error must not stay. `spare` takes the last box
    # that the pool had before. The last buffer tells, to the byte.
    (live / "huge.eigs").write_text("#" * 7000000 + "\nx is 1\n")
    for name in ("heavy", "wide"):
        (packages / name).mkdir()
        (packages / name / f"{name}.eigs").write_text("x is 1\n")
    with open(packages / "heavy" / "eigs.json", "wb") as manifest:
        manifest.truncate(30 * MIB)

    def buffer_after_refusal(site, size):
        return recorded(f'''held is buffer of 250000
ids is range of 100
i is 0
loop while i < 100:
    ids[i] is 4611686018427387904 + i
    i is i + 1
ring is {{"ids": ids}}
ring.self is ring
ids is null
ring is null
spare is 4611686018427387904 + i
try:
    {site}
catch e:
    print of e.kind
try:
    last is byte_buffer of {size}
    print of "fits"
catch e:
    print of e.kind
''', (site, size))

    for site in ('load_file of "huge.eigs"', "import huge", 'read_bytes_buf of "huge.eigs"', "import heavy"):
        turning_point(lambda size: buffer_after_refusal(site, size), 1500000, 2500000,
                      (b"limit\nfits\n", b"limit\nlimit\n"))
    # The collector still holds `drop` when the program releases it, and looks at
    # the 50 lists around it first. The refusal lets go of it in both runs, or the
    # handler would keep its room above the limit in one of them.
    turning_point(lambda size: recorded(f'''pad is byte_buffer of 3880000
drop is [byte_buffer of 100000]
also is drop
keep is []
i is 0
loop while i < 50:
    if i == 25:
        drop is null
    item is [i]
    append of [keep, item]
    i is i + 1
item is null
also is null
outcome is "fits"
try:
    try:
        import heavy
    catch e:
        last is byte_buffer of {size}
catch e:
    outcome is e.kind
print of outcome
''', ("import heavy", size)), 1000, 400000, (b"fits\n", b"limit\n"))
    # A manifest can also need too much once it is decoded. No request for these
    # lists is large enough to be charged: the decoder has to ask between them.
    (packages / "wide" / "eigs.json").write_text(
        json.dumps({"name": "wide", "lists": [[[[]] * 40] * 40] * 25}))
    turning_point(lambda held: recorded(f'''held is byte_buffer of {held}
try:
    import wide
    print of "fits"
catch e:
    print of e.kind
''', ("import wide", held)), 0, 4000000, (b"fits\n", b"limit\n"))
    # Beside dead rings, a manifest fits only once they are reclaimed; one of
    # these two is then refused for what it requires. So does a module of 11 MB,
    # which the recorder refuses, as larger than a tape may hold. Replay knows of
    # none of these sizes. The last buffer tells whether it reclaimed at the same
    # point: it needs the later rings, and no scan is due.
    for name, needs in (("roomy", ">=0.1.0"), ("picky", ">=99.0.0")):
        (packages / name).mkdir()
        (packages / name / "eigs.json").write_text(json.dumps({
            "name": name, "about": "d" * 2500000, "requires": {"eigenscript": needs}}))
        (packages / name / f"{name}.eigs").write_text("x is 1\n")
    (live / "vast.eigs").write_text("#" * 11000000 + "\nx is 1\n")
    for site, cap, held, rings, ends in (
            ("import roomy", 4 * MIB, 0, 14, (b"loaded\nfits\n", b"loaded\nlimit\n")),
            ("import picky", 4 * MIB, 0, 14, (b"io\nfits\n", b"io\nlimit\n")),
            ("import vast", 12 * MIB, 4000000, 26, (b"io\nfits\n", b"io\nlimit\n")),
            ('load_file of "vast.eigs"', 12 * MIB, 4000000, 26, (b"io\nfits\n", b"io\nlimit\n"))):
        turning_point(lambda size: recorded(f'''held is byte_buffer of {held}
define leave(n) as:
    loop while n > 0:
        local ring is {{"pad": buffer of 32768}}
        ring.self is ring
        n is n - 1
leave of {rings}
try:
    {site}
    print of "loaded"
catch e:
    print of e.kind
    e is null
leave of 4
try:
    last is byte_buffer of {size}
    print of "fits"
catch e:
    print of e.kind
''', (site, size), cap), (cap - held) // 2, cap - held, ends)
    # The program lets go of a long chain, and one reclaim frees only a part of it.
    # This import reclaims twice, for its manifest and then for its text. Had the
    # replay done so once, its module would not fit.
    (packages / "asks").mkdir()
    (packages / "asks" / "eigs.json").write_text(json.dumps(
        {"name": "asks", "a": "d" * 1000000, "b": "d" * 1000000, "c": "d" * 400000}))
    (packages / "asks" / "asks.eigs").write_text("#" * 2900000 + "\nx is 1\n")
    turning_point(lambda size: recorded(f'''chain is null
i is 0
loop while i < 72:
    chain is [chain, byte_buffer of 100000]
    i is i + 1
try:
    big is buffer of 4000000
catch e:
    big is null
node is chain
loop while node != null:
    node is node[0]
chain is null
pad is byte_buffer of 600000
import asks
try:
    last is byte_buffer of {size}
    print of "fits"
catch e:
    print of e.kind
''', ("import asks", size), 8 * MIB), MIB, 8 * MIB, (b"fits\n", b"limit\n"))
    # What such a record says of the collector is checked before it is used.
    recorded('''define leave(n) as:
    loop while n > 0:
        local ring is {"pad": buffer of 32768}
        ring.self is ring
        n is n - 1
leave of 14
import roomy
''', "a record to damage")
    whole = tape.read_bytes()
    note = re.search(rb'^N 0 import_source=.*roomy\.eigs", 7, (1, 0, 0, 2, \d+, \d+, \d+)\]$', whole, re.M)
    if not note:
        raise AssertionError(("this import must scan", whole[-2000:]))
    good, int_max = note[1].decode().split(", "), (1 << 31) - 1
    damaged = [good[:1], good[:6], good + ["0"], ["1.5"] + good[1:], ['"1"'] + good[1:]]
    for at, most in enumerate(((1 << 63) - 2, 4 * MIB, None, 2, int_max, int_max, int_max)):
        for bad in ("-1", "null") + ((str(most + 1),) if most else ()):
            damaged.append(good[:at] + [bad] + good[at + 1:])
    for bad in map(", ".join, damaged):
        tape.write_bytes(whole[:note.start(1)] + bad.encode() + whole[note.end(1):])
        run = subprocess.run([binary, "test.eigs"], cwd=bare, timeout=60, capture_output=True,
                             env={**env, "EIGS_MAX_HEAP": str(4 * MIB), "EIGS_REPLAY": str(tape)})
        if run.returncode == 0 or b"import_source: malformed source record" not in run.stderr:
            raise AssertionError(("a damaged record must be refused", bad, run.returncode, run.stderr[-500:]))
    # What was reclaimed or requested before is not a matter of the module's record.
    recorded("try:\n    big is buffer of 4000000\ncatch e:\n    import m3000\n", "reclaimed before")
    records = [line for line in tape.read_bytes().splitlines() if line.startswith(b"N 0 import_source=")]
    if len(records) != 1 or not re.search(rb'm3000\.eigs", 28890\]$', records[0]):
        raise AssertionError(("a record must have only its own reclaim", records))
    # The size of a file that cannot be opened is asked about too, which
    # reclaims. Root can open it, and loads one more module.
    locked = live / "locked.eigs"
    locked.write_text("#" * (3 * MIB // 2) + "\nx is 1\n")
    locked.chmod(0)
    for site in ('load_file of "locked.eigs"', "import locked"):
        turning_point(lambda size: recorded(f'''held is buffer of 250000
define leave(n) as:
    loop while n > 0:
        local ring is {{"pad": buffer of 32768}}
        ring.self is ring
        n is n - 1
leave of 3
try:
    {site}
catch e:
    e is null
leave of 4
try:
    last is byte_buffer of {size}
    print of "fits"
catch e:
    print of e.kind
''', (site, size)), 100000, 3000000, (b"fits\n", b"limit\n"))
    # A refusal scans for cycles once 4 MiB have been allocated since the last
    # scan. Counting the taped chunks would bring that scan forward: replay
    # would reclaim these dead rings and run the module the recording refused.
    (live / "rings.eigs").write_text("#" * 1300000 + "\nx is 1\n")
    for site in ('load_file of "rings.eigs"', "import rings"):
        outcome = recorded(f'''held is buffer of 250000
define leave(n) as:
    loop while n > 0:
        local ring is {{"pad": buffer of 32768}}
        ring.self is ring
        n is n - 1
try:
    big is buffer of 4194304
catch e:
    big is null
leave of 4
outcome is "loaded"
try:
    {site}
catch e:
    outcome is e.kind
print of outcome
''', site)
        if outcome != (0, b"limit\n"):
            raise AssertionError(("the rings must keep the module out", site, outcome))
    # The same over 200 turns that each leave a ring and read a module, just
    # below the limit. What a reader allocates besides the text differs between
    # the two runs. Counted, it moved a refusal or a scan, and with it all later
    # ones: at each of these sizes for some sites, and at one or more for each.
    text = "#" * 31500 + "\nx is 1\n"
    (live / "plugin.eigs").write_text(text)
    (live / "nothing.eigs").write_text("")
    (live / "math.eigs").write_text("x is 1\n")
    for turn in range(200):
        (live / f"plugin{turn}.eigs").write_text(text)
    (package / "packed.eigs").write_text("x is 1\n")
    refused = 0
    sites = ('load_file of "plugin.eigs"', 'load_file of "nothing.eigs"', 'load_file of "missing.eigs"',
             'eval of f"import plugin{turn}"', "import packed", "import math", "import missing")
    for site in sites:
        for base in (425000, 429000, 432000, 445000):
            result = recorded(f'''base is buffer of {base}
define job(turn) as:
    local ring is {{"pad": buffer of (2000 + ((turn * 7919) % 5000))}}
    ring.self is ring
    {site}
refused is []
turn is 0
loop while turn < 200:
    try:
        try:
            job of turn
        catch e:
            if e.kind == "limit":
                append of [refused, turn]
    catch e:
        append of [refused, turn]
    turn is turn + 1
print of (len of refused)
print of refused
''', (site, base))
            if result[0] != 0:
                raise AssertionError(("the turns must finish", site, base, result))
            refused += int(result[1].split()[0])
    if not refused:
        raise AssertionError("no turn reached the limit")
    print(f"modules: {count} programs, {points} turning points in {sizes} sizes, "
          f"2 beside dead rings, {len(sites) * 4} loops with {refused} refusals")


def main(binary):
    binary = os.path.abspath(binary)
    raised = Counter()
    shapes = Counter()
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for index, case in enumerate(cases()):
            name, size, *_, where = case
            path = root / "input"
            if name == "ls":
                path = root / str(size)
                if not path.exists():
                    path.mkdir()
                    for entry in range(size):
                        (path / str(entry)).touch()
            elif name.startswith("read_"):
                path.write_bytes(b"a" * size)
            try:
                pending = check(binary, root / "test.eigs", root / "run.tape", path, case)
                if pending is not None:
                    raised[name] += 1
                    shapes[name, where] += 1
                    if where == "pending":
                        shapes["pending=1"] += pending
            except Exception as exc:
                raise RuntimeError(f"seed={SEED} case={index} {case}") from exc
        check_rerecord(binary, root)
        check_modules(binary, root)
    for name in ("ls", "args", "read_bytes", "read_text", "random_normal", "read_bytes_buf"):
        print(f"{name}: {raised[name]} recorded raises")
    # Listings and arguments exercise all three refusal sites below.
    for name in ("ls", "args"):
        if raised[name] < 10:
            raise AssertionError(("too few recorded raises", name, raised[name]))
        for where in ("handler", "after", "nested"):
            if not shapes[name, where]:
                raise AssertionError(("missing recorded limit", name, where))
    print(f"pending=1: {shapes['pending=1']}, cycles: {shapes['ls', 'cycles']}")
    if shapes["pending=1"] < 20 or not shapes["ls", "cycles"]:
        raise AssertionError(("missing raise shape", shapes))
    print(f"PASS: {index + 1} heap replay programs (seed {SEED})")


if __name__ == "__main__":
    main(sys.argv[1])
