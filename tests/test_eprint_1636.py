#!/usr/bin/env python3
"""#1636: `eprint of value` writes print's rendering to the open stderr stream.

Usage: test_eprint_1636.py <eigenscript>
       test_eprint_1636.py --selftest <eigenscript>

Each check prints `PASS: <what>`, `FAIL: <what>` or `SKIP: <what>`, then one
summary line `eprint contract: P passed, F failed, S skipped (D declared)`.
Exit 0 only when nothing failed and P + S == D. A SKIP is allowed only off
Linux, for the one control that depends on Linux's /dev/stderr semantics.

Every stream a run hands back is also scanned for a sanitizer report, whatever
its own row compares, and the last row fails on any report or on a scan count
other than the declared one (#2694 review). --selftest runs each targeted
row and the stream check first as a control and then with a fault. Only
the named rows may fail. The last fault builds a scratch CLI whose eprint
skips the write lock while another thread is parsing (#2711).

The rows follow the decision comment on #1636 (2026-10-18):
  - stdout and stderr redirected separately each hold only their own lines;
  - `> log 2>&1` keeps alternating print/eprint lines in program order;
  - eprint does not open a pathname (a socket on fd 2 still receives it);
  - capture (EIGS_TRACE) and replay (EIGS_REPLAY) of the alternating program
    give the live run's separate and merged streams; replay re-executes eprint
    with the tape's values, as it re-executes print;
  - a failed stderr write raises `io` (caught: its kind; uncaught: exit 1),
    and the host's SIGPIPE disposition is left as inherited in both
    directions: default kills the process, ignored gives the `io` error;
  - no eprint line is lost while another thread is inside a window that
    silences its own parse diagnostics (try_parse,
    sandbox_run's compile step, the --json parse guard), and two such
    windows on different threads never silence a later eprint.
Two more come from the #2694 reviews: an eprint blocked on a full stderr pipe
stalls no window on another thread, before or inside that window; and lines
longer than PIPE_BUF from two threads' eprints arrive whole, including
while a third thread loops in try_parse.
"""
import fcntl
import json
import os
from pathlib import Path
import re
import select
import shlex
import signal
import socket
import subprocess
import sys
import tempfile
import time

DECLARED = 27
TIMEOUT = 30
SAN = ('AddressSanitizer', 'LeakSanitizer', 'UndefinedBehaviorSanitizer',
       'ThreadSanitizer', 'runtime error:')
# Streams scanned on Linux; off Linux the skipped /dev/stderr control
# scans 2 fewer.
SCANS_DECLARED = 51
ROW_API = ('`eigenscript --api --json` lists eprint as a builtin, exits 0 and '
           'prints no sanitizer report')
ROW_CLOCK = ('replay eprints the recorded clock value the capture eprinted '
             '(a live run eprints its own, differing value)')
ROW_SCAN = ('no stream any row captured carries a sanitizer report, and every '
            'declared stream was scanned')
# The line --selftest deletes from a copy of this file: run_merged's scan().
MERGED_SCAN = "    scan('merged ' + label(prog, extra_env), merged)\n"


T_LEN, T_N = 5000, 400
ROW_WRITERS = ('two threads eprinting %d lines of %d bytes each into one stderr pipe: '
               'every line arrives whole' % (T_N, T_LEN))
ROW_PARSING = ROW_WRITERS + ' while main loops in try_parse'


def build_lock_plant(d):
    """#2711: drop the eprint lock only inside a quiet parse. The window
    counter exists only in the scratch build. Force a short write there,
    even on hosts that cannot shrink the pipe. Both the control and the
    mutant retry the remainder through stderr_writev_all."""
    root = Path(__file__).resolve().parents[1]
    source = (root / 'src/eigenscript.c').read_text()
    begin = 'void eigs_diag_suppress_begin(void) {'
    end = 'void eigs_diag_suppress_end(void) {'
    lock = 'pthread_mutex_lock(&g_stderr_write_mu);'
    unlock = 'pthread_mutex_unlock(&g_stderr_write_mu);'
    edits = [
        (begin, 'static _Atomic unsigned windows;\n' + begin + '\n    ++windows;'),
        (end, end + '\n    --windows;'),
        (lock, 'int locked = !windows || !getenv("EIGS_PLANT_LOCK");\n    if (locked) ' + lock),
        (unlock, 'if (locked) ' + unlock),
        ('ssize_t w = writev(fd, iov, cnt);', '''ssize_t w;
        if (iov->iov_len > 4096) {
            w = write(fd, iov->iov_base, 4096);
            if (w > 0) usleep(100);
        } else {
            w = writev(fd, iov, cnt);
        }'''),
    ]
    for site, replacement in edits:
        if source.count(site) != 1:
            raise RuntimeError('expected one eprint plant site: ' + site)
        source = source.replace(site, replacement)
    scratch = Path(d) / 'eigenscript.c'
    scratch.write_text(source)
    binary = str(Path(d) / 'plant')
    sources = subprocess.check_output(['make', '--no-print-directory', '-s', 'print-SOURCES'],
                                      cwd=root, text=True).split()
    sources[sources.index('src/eigenscript.c')] = str(scratch)
    flags = (root / 'tools/werror_flags.txt').read_text().split()
    if not flags:
        raise RuntimeError('empty tools/werror_flags.txt')
    cc = shlex.split(os.environ.get('CC', 'cc'))
    subprocess.run([*cc, *flags, '-O0', '-Isrc', '-DEIGENSCRIPT_EXT_HTTP=0',
                    '-DEIGENSCRIPT_EXT_DB=0', *sources, '-lm', '-lpthread', '-o', binary],
                   cwd=root, check=True)
    return binary


def check_probe(harness, binary, probe, failures=(), evidence=None):
    result = subprocess.run([sys.executable, harness, binary, '--probe', probe],
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, timeout=TIMEOUT)
    out = result.stdout
    fails = [line[6:] for line in out.splitlines() if line.startswith('FAIL: ')]
    summary = ('eprint contract: %d passed, %d failed, 0 skipped (2 declared)'
               % (2 - len(failures), len(failures)))
    if (result.returncode != int(bool(failures)) or fails != list(failures)
            or summary not in out.splitlines() or (evidence and not re.search(evidence, out))):
        raise RuntimeError('%s: expected %s, red rows %r, evidence %r; exit %d\n%s'
                           % (probe, summary, failures, evidence, result.returncode, out))


def selftest(real):
    """Exercise only the contract rows that decide each fault, including
    the stream count. Require a clean control before accepting any red."""
    started = time.monotonic()
    live_clock = ('case "$*" in *clk.eigs*)\n'
                  '    if [ -z "${EIGS_TRACE:-}" ] && [ -z "${EIGS_REPLAY:-}" ]; then\n'
                  '        %s\n'
                  '    fi;;\n'
                  'esac\n')
    ubsan = 'echo "src/vm.c:1:1: runtime error: planted by --selftest" >&2'
    plants = [
        ('api-ubsan', 'api',
         'case " $* " in *" --api "*) "$REAL" "$@"; rc=$?; %s; exit $rc;; esac\n' % ubsan,
         [ROW_API, ROW_SCAN]),
        ('clock-live-ubsan', 'clock', live_clock % ('"$REAL" "$@"; rc=$?; %s; exit $rc' % ubsan),
         [ROW_CLOCK, ROW_SCAN]),
        ('clock-live-exit', 'clock', live_clock % 'exit 3', [ROW_CLOCK]),
        ('clock-live-empty', 'clock', live_clock % 'exit 0', [ROW_CLOCK]),
        ('scan-dropped', 'merged', '', [ROW_SCAN]),
        ('lock-outside-parse', 'parsing', 'export EIGS_PLANT_LOCK=1\n', [ROW_PARSING]),
    ]
    print('PLAN: %d' % len(plants), flush=True)
    ok_n = bad_n = 0
    with tempfile.TemporaryDirectory() as d:
        for name, probe, body, failures in plants:
            harness = Path(__file__).resolve()
            binary = real
            evidence = None
            try:
                check_probe(harness, real, probe)
                if name == 'scan-dropped':
                    source = harness.read_text()
                    if source.count(MERGED_SCAN) != 1:
                        raise RuntimeError('expected one merged scan call')
                    harness = Path(d) / 'scan_dropped.py'
                    harness.write_text(source.replace(MERGED_SCAN, ''))
                    evidence = 'scanned 0 of 1 declared streams'
                elif name == 'lock-outside-parse':
                    binary = build_lock_plant(d)
                    check_probe(harness, binary, probe)
                    # A crash, timeout or missing output is not a torn line.
                    evidence = (r"rc=0 pipe size=.*\n    stdout=b'done\\n'\n"
                                r"    lines=%d whole a=\d+ whole b=\d+ torn=[1-9]" % (2 * T_N))
                wrapper = Path(d) / (name + '.sh')
                wrapper.write_text('#!/bin/sh\nREAL=%s\n%sexec "$REAL" "$@"\n'
                                   % (shlex.quote(binary), body))
                wrapper.chmod(0o755)
                if name == 'lock-outside-parse':
                    check_probe(harness, wrapper, 'writers')
                check_probe(harness, wrapper, probe, failures, evidence)
            except (OSError, RuntimeError, subprocess.SubprocessError) as exc:
                bad_n += 1
                print('  FAIL: plant %s: %s' % (name, exc), flush=True)
            else:
                ok_n += 1
                print('  PASS: plant %s: only the expected rows failed' % name, flush=True)
    print('eprint selftest wall time: %.3f s' % (time.monotonic() - started), flush=True)
    print('eprint selftest: %d passed, %d failed' % (ok_n, bad_n), flush=True)
    return 0 if bad_n == 0 and ok_n == len(plants) else 1


if sys.argv[1:2] == ['--selftest']:
    if len(sys.argv) != 3:
        print('usage: %s --selftest <eigenscript>' % sys.argv[0], file=sys.stderr)
        sys.exit(2)
    sys.exit(selftest(os.path.abspath(sys.argv[2])))

BIN = os.path.abspath(sys.argv[1])
passed = failed = skipped = 0
san_seen = []
scanned = 0


def scan(where, *streams):
    """Every stream a run hands back comes through here, whatever its own row
    compares. Row 1 once compared only the JSON on stdout and threw the
    probe's stderr away, so a recoverable UBSan report there passed and the
    section's rc_ok never saw it (#2694 review)."""
    global scanned
    for s in streams:
        scanned += 1
        text = (s or b'').decode('utf-8', 'replace')
        for line in text.splitlines():
            if any(m in line for m in SAN):
                san_seen.append('%s: %s' % (where, line[:200]))
                break


def label(prog, extra_env):
    return os.path.basename(prog) + ''.join(' ' + k for k in sorted(extra_env or {}))


def env():
    e = {k: v for k, v in os.environ.items() if not k.startswith('EIGS_')}
    return e


def row(ok, what, detail=''):
    global passed, failed
    if ok:
        passed += 1
        print('PASS: ' + what, flush=True)
    else:
        failed += 1
        print('FAIL: ' + what, flush=True)
        if detail:
            for line in str(detail).splitlines()[:30]:
                print('    ' + line, flush=True)


def skip(what):
    global skipped
    skipped += 1
    print('SKIP: ' + what, flush=True)


def write_prog(d, name, text):
    p = os.path.join(d, name)
    with open(p, 'w') as f:
        f.write(text)
    return p


def run_split(prog, extra_env=None, cwd=None):
    """stdout and stderr to two separate pipes."""
    e = env()
    if extra_env:
        e.update(extra_env)
    r = subprocess.run([BIN, prog], stdout=subprocess.PIPE,
                       stderr=subprocess.PIPE, env=e, cwd=cwd,
                       timeout=TIMEOUT)
    scan('split ' + label(prog, extra_env), r.stdout, r.stderr)
    return r.returncode, r.stdout, r.stderr


def run_merged(prog, log, extra_env=None, cwd=None):
    """The shell's own `> log 2>&1`: one open file description on fds 1 and 2."""
    e = env()
    if extra_env:
        e.update(extra_env)
    r = subprocess.run(['sh', '-c', '"$0" "$1" > "$2" 2>&1', BIN, prog, log],
                       env=e, cwd=cwd, timeout=TIMEOUT)
    with open(log, 'rb') as f:
        merged = f.read()
    scan('merged ' + label(prog, extra_env), merged)
    return r.returncode, merged


def clean(*streams):
    return not any(s in x.decode('utf-8', 'replace') for x in streams for s in SAN)


ALT_N = 40
ALT = ('for i in range of %d:\n'
       '    print of f"out-{i}"\n'
       '    eprint of f"err-{i}"\n' % ALT_N)
ALT_OUT = ''.join('out-%d\n' % i for i in range(ALT_N)).encode()
ALT_ERR = ''.join('err-%d\n' % i for i in range(ALT_N)).encode()
ALT_MERGED = ''.join('out-%d\nerr-%d\n' % (i, i) for i in range(ALT_N)).encode()

def api_row(d):
    # 1. The builtin/API surface lists it.
    #    Its stderr is part of the row: a recoverable UBSan report there
    #    exits 0 beside valid JSON (#2694 review).
    api = subprocess.run([BIN, '--api', '--json'], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, env=env(), timeout=TIMEOUT)
    scan('--api --json', api.stdout, api.stderr)
    try:
        names = json.loads(api.stdout)['builtins']
    except Exception as exc:  # report the tool's own words
        names = []
        api_why = 'api parse: %s' % exc
    else:
        api_why = '' if 'eprint' in names else 'eprint missing from --api --json builtins'
    row(api.returncode == 0 and 'eprint' in names and clean(api.stdout, api.stderr),
        ROW_API,
        'rc=%d %s\nstderr:\n%s' % (api.returncode, api_why,
                                   api.stderr.decode('utf-8', 'replace')))


def merged_row(d):
    # 3. `> log 2>&1`: complete expected order and bytes.
    alt = write_prog(d, 'alt.eigs', ALT)
    rc, merged = run_merged(alt, os.path.join(d, 'alt.log'))
    row(rc == 0 and merged == ALT_MERGED,
        '`> log 2>&1` keeps %d alternating print/eprint lines in program order' % (2 * ALT_N),
        'rc=%d\nlog=%r' % (rc, merged[:400]))


def clock_row(d):
    # 8. Replay re-executes eprint with tape-served values: a clock read
    #    eprinted at capture is eprinted again, unchanged, at replay.
    clk = write_prog(d, 'clk.eigs',
                     't is monotonic_ns of null\n'
                     'print of ["out", t]\n'
                     'eprint of ["err", t]\n')
    tape_c = os.path.join(d, 'clk.tape')
    c_live = run_split(clk)
    c_cap = run_split(clk, {'EIGS_TRACE': tape_c})
    c_rep = run_split(clk, {'EIGS_REPLAY': tape_c})
    #    Each run prints one clock line, and its stderr is that line with
    #    "out" read as "err", the live run's included: it was once compared
    #    only by inequality, so a report or a nonzero exit there passed, and
    #    then a live run that printed nothing did (#2694 review).
    def clock_pair(r):
        return (r[0] == 0 and re.fullmatch(rb'\["out", -?[0-9]+\]\n', r[1]) is not None
                and r[2] == r[1].replace(b'"out"', b'"err"'))
    ok = (clock_pair(c_live) and clock_pair(c_cap) and c_cap == c_rep
          and c_live[2] != c_cap[2])
    row(ok, ROW_CLOCK,
        'live=%r\ncapture=%r\nreplay=%r' % (c_live, c_cap, c_rep))


def writers_row(d, parsing):
    # 16. Two workers eprint 400 lines of 5000 bytes each into one stderr
    #     pipe (#2694 review). A pipe write is atomic only up to PIPE_BUF
    #     bytes, so two such lines interleave unless eprint holds a lock
    #     across its whole write. Every line must arrive whole. Linux keeps
    #     a longer write whole too unless the pipe fills during it, so there
    #     the pipe is shrunk to one page: every line then waits mid-write.
    ta, tb = b'a' * T_LEN, b'b' * T_LEN
    # Main is the third thread. Start the writers together and keep
    # parsing until both have finished, including the slower writer's tail.
    source = ('go is channel of 2\n'
              'done is channel of 2\n'
              'define w(line, n) as:\n'
              '    recv of go\n'
              '    local i is 0\n'
              '    loop while i < n:\n'
              '        eprint of line\n'
              '        i is i + 1\n'
              '    send of [done, true]\n'
              '    return n\n'
              'x is spawn of [w, "%s", %d]\n'
              'y is spawn of [w, "%s", %d]\n'
              'send of [go, true]\n'
              'send of [go, true]\n' % (ta.decode(), T_N, tb.decode(), T_N))
    if parsing:
        source += ('finished is 0\n'
                   'loop while finished < 2:\n'
                   '    try_parse of "%s"\n'
                   '    if (try_recv of done) != null:\n'
                   '        finished += 1\n' % ('a is 1\\n' * 128))
    source += 'thread_join of x\nthread_join of y\nprint of "done"\n'
    torn = write_prog(d, 'torn_parse.eigs' if parsing else 'torn.eigs', source)
    reader, writer = os.pipe()
    pipe_size = 'default'
    if sys.platform.startswith('linux'):
        pipe_size = fcntl.fcntl(writer, fcntl.F_SETPIPE_SZ, os.sysconf('SC_PAGESIZE'))
    p = subprocess.Popen([BIN, torn], stdout=subprocess.PIPE, stderr=writer, env=env())
    os.close(writer)
    out, err, live = b'', bytearray(), {p.stdout.fileno(): 'out', reader: 'err'}
    deadline = time.monotonic() + TIMEOUT
    while live and time.monotonic() < deadline:
        for fd in select.select(list(live), [], [], max(0, deadline - time.monotonic()))[0]:
            chunk = os.read(fd, 65536)
            if not chunk:
                del live[fd]
            elif live[fd] == 'out':
                out += chunk
            else:
                err.extend(chunk)
    if live:
        p.kill()
    rc = p.wait()
    p.stdout.close()
    os.close(reader)
    scan('torn ' + label(torn, None), out, err)
    lines = bytes(err).split(b'\n')
    tail = lines.pop()
    bad = [l for l in lines if l not in (ta, tb)]
    row(rc == 0 and out == b'done\n' and tail == b'' and not bad
        and lines.count(ta) == T_N and lines.count(tb) == T_N,
        ROW_PARSING if parsing else ROW_WRITERS,
        'rc=%d%s pipe size=%s\nstdout=%r\nlines=%d whole a=%d whole b=%d torn=%d '
        'unterminated tail=%d bytes\nfirst torn line: %d bytes, head=%r'
        % (rc, ' (killed: streams open after %ds)' % TIMEOUT if live else '', pipe_size, out,
           len(lines), lines.count(ta), lines.count(tb), len(bad), len(tail),
           len(bad[0]) if bad else 0, bad[0][:80] if bad else b''))


def finish(declared, want_scans):
    # 17. The stream scan. Rows 10, 14 and 15 point fd 2 at a pipe and read sanitizer
    #     reports from log_path files instead; their stdout is scanned here.
    row(not san_seen and scanned == want_scans, ROW_SCAN,
        'scanned %d of %d declared streams\n%s' % (scanned, want_scans, '\n'.join(san_seen)))

    print('eprint contract: %d passed, %d failed, %d skipped (%d declared)'
          % (passed, failed, skipped, declared), flush=True)
    ok = failed == 0 and passed + skipped == declared
    if sys.platform.startswith('linux') and skipped:
        ok = False
    sys.exit(0 if ok else 1)


# A probe always runs one contract row plus the final stream check. Counts
# are independent of scan() so deleting a call must still fail the probe.
if sys.argv[2:3] == ['--probe']:
    run, streams = {
        'api': (api_row, 2),
        'clock': (clock_row, 6),
        'merged': (merged_row, 1),
        'writers': (lambda d: writers_row(d, False), 2),
        'parsing': (lambda d: writers_row(d, True), 2),
    }[sys.argv[3]]
    with tempfile.TemporaryDirectory() as d:
        run(d)
    finish(2, streams)


with tempfile.TemporaryDirectory() as d:
    api_row(d)

    # 2. Separate redirection: each stream holds only its own lines.
    alt = write_prog(d, 'alt.eigs', ALT)
    rc, out, err = run_split(alt)
    row(rc == 0 and out == ALT_OUT and err == ALT_ERR and clean(out, err),
        'stdout and stderr redirected separately each hold only their own %d lines' % ALT_N,
        'rc=%d\nstdout=%r\nstderr=%r' % (rc, out[:200], err[:400]))

    merged_row(d)

    # 4. A print line written before eprint survives in the shared log (the
    #    write_text of ["/dev/stderr", s] truncation the issue reports).
    first = write_prog(d, 'first.eigs', 'print of "out-1"\neprint of "err-1"\nprint of "out-2"\n')
    rc, merged = run_merged(first, os.path.join(d, 'first.log'))
    row(rc == 0 and merged == b'out-1\nerr-1\nout-2\n',
        'a print line written before eprint survives in the shared log',
        'rc=%d\nlog=%r' % (rc, merged))

    # 5. Rendering, newline and return value match print's.
    vals = write_prog(d, 'vals.eigs',
                      'vs is ["s", "", 3, -7, 2.5, -0.0, 1e300, 0.1, [1, "a", [2, []]], {"k": 1, "j": [true]}, null, true, false, 1 / 0, buffer of 2]\n'
                      'for v in vs:\n'
                      '    print of v\n'
                      '    eprint of v\n')
    rc, out, err = run_split(vals)
    row(rc == 0 and out == err and out.count(b'\n') == 15 and clean(out, err),
        'eprint writes the same bytes as print, newline included, for 15 value shapes',
        'rc=%d\nstdout=%r\nstderr=%r' % (rc, out, err))
    ret = write_prog(d, 'ret.eigs',
                     'p is print of "p"\n'
                     'r is eprint of "r"\n'
                     'print of [type of p, type of r, p == r]\n')
    rc, out, err = run_split(ret)
    row(rc == 0 and out == b'p\n["null", "null", true]\n' and err == b'r\n',
        'eprint returns what print returns (null)',
        'rc=%d\nstdout=%r\nstderr=%r' % (rc, out, err))

    # 6. No pathname: a socket on fd 2 cannot be reopened through /dev/stderr
    #    on Linux (ENXIO), yet eprint's line arrives on it.
    def with_socket_stderr(prog):
        a, b = socket.socketpair()
        try:
            p = subprocess.Popen([BIN, prog], stdout=subprocess.PIPE,
                                 stderr=b.fileno(), env=env())
            b.close()
            out, _ = p.communicate(timeout=TIMEOUT)
            chunks = []
            a.settimeout(TIMEOUT)
            while True:
                c = a.recv(65536)
                if not c:
                    break
                chunks.append(c)
            got = b''.join(chunks)
            scan('socket ' + label(prog, None), out, got)
            return p.returncode, out, got
        finally:
            a.close()
    sock = write_prog(d, 'sock.eigs', 'eprint of "to-socket"\nprint of "done"\n')
    rc, out, got = with_socket_stderr(sock)
    row(rc == 0 and out == b'done\n' and got == b'to-socket\n',
        'eprint reaches a socket on fd 2 (the open stream, no pathname)',
        'rc=%d\nstdout=%r\nsocket=%r' % (rc, out, got))
    ctrl = write_prog(d, 'ctrl.eigs',
                      'try:\n'
                      '    write_text of ["/dev/stderr", "via-path\\n"]\n'
                      '    print of "opened"\n'
                      'catch e:\n'
                      '    print of e.kind\n')
    if sys.platform.startswith('linux'):
        rc, out, got = with_socket_stderr(ctrl)
        row(rc == 0 and out == b'io\n' and got == b'',
            'control: write_text of ["/dev/stderr", s] cannot reopen that socket (Linux), so the row above used no path',
            'rc=%d\nstdout=%r\nsocket=%r' % (rc, out, got))
    else:
        skip('control: reopening a socket through /dev/stderr fails only on Linux')

    # 7. Capture and replay: live, capture and replay agree on both separate
    #    streams and on the merged stream.
    tape_s = os.path.join(d, 'split.tape')
    tape_m = os.path.join(d, 'merged.tape')
    live = run_split(alt)
    cap = run_split(alt, {'EIGS_TRACE': tape_s})
    rep = run_split(alt, {'EIGS_REPLAY': tape_s})
    want = (0, ALT_OUT, ALT_ERR)
    row(live == want and cap == want and rep == want,
        'live, EIGS_TRACE capture and EIGS_REPLAY replay give the same separate stdout and stderr',
        'live=%r\ncapture=%r\nreplay=%r' % (live[:1] + (live[2][:80],), cap[:1] + (cap[2][:80],), rep[:1] + (rep[2][:80],)))
    m_live = run_merged(alt, os.path.join(d, 'm_live.log'))
    m_cap = run_merged(alt, os.path.join(d, 'm_cap.log'), {'EIGS_TRACE': tape_m})
    m_rep = run_merged(alt, os.path.join(d, 'm_rep.log'), {'EIGS_REPLAY': tape_m})
    row(m_live == m_cap == m_rep == (0, ALT_MERGED),
        'live, capture and replay give the same merged `> log 2>&1` stream',
        'live=%r\ncapture=%r\nreplay=%r' % (m_live[1][:80], m_cap[1][:80], m_rep[1][:80]))

    clock_row(d)

    # 9. Threads: a worker's eprint is ordered before main's output by the
    #    join, the program's own synchronization (no total order is promised
    #    for independent unsynchronized threads).
    thr = write_prog(d, 'thr.eigs',
                     'define work(x) as:\n'
                     '    eprint of f"worker-{x}"\n'
                     '    return x\n'
                     'h is spawn of [work, 1]\n'
                     'thread_join of h\n'
                     'print of "main-after-join"\n'
                     'eprint of "main-err"\n')
    rc, merged = run_merged(thr, os.path.join(d, 'thr.log'))
    row(rc == 0 and merged == b'worker-1\nmain-after-join\nmain-err\n',
        "a spawned worker's eprint precedes main's lines once main joins it",
        'rc=%d\nlog=%r' % (rc, merged))

    # 10. Failed stderr writes. fd 2 is a pipe whose reader closed before launch.
    #     A sanitizer report would go to that closed fd 2, where nothing
    #     reads it, and ASan/UBSan halt with exit 1 -- the status row 14
    #     expects. So each run sends sanitizer reports to a log_path file
    #     instead, and a row fails if any report file was written (#2306).
    def closed_pipe_stderr(prog, keep_ignored):
        reader, writer = os.pipe()
        os.close(reader)
        san_dir = tempfile.mkdtemp(dir=d)
        e = env()
        for var in ('ASAN_OPTIONS', 'UBSAN_OPTIONS', 'TSAN_OPTIONS', 'LSAN_OPTIONS'):
            prior = e.get(var, '')
            e[var] = (prior + ':' if prior else '') + 'log_path=' + os.path.join(san_dir, 'report')
        try:
            r = subprocess.run([BIN, prog], stdout=subprocess.PIPE, stderr=writer,
                               env=e, timeout=TIMEOUT,
                               restore_signals=not keep_ignored)
        finally:
            os.close(writer)
        reports = ''
        for name in sorted(os.listdir(san_dir)):
            with open(os.path.join(san_dir, name), 'rb') as f:
                reports += name + ':\n' + f.read().decode('utf-8', 'replace')
        scan('closed-pipe ' + label(prog, None), r.stdout)
        return r.returncode, r.stdout, reports
    caught = write_prog(d, 'caught.eigs',
                        'try:\n'
                        '    eprint of "lost"\n'
                        'catch e:\n'
                        '    print of e.kind\n'
                        '    print of e.message\n'
                        'print of "after"\n')
    rc, out, san = closed_pipe_stderr(caught, True)
    lines = out.split(b'\n')
    row(not san and rc == 0 and len(lines) == 4 and lines[0] == b'io'
        and lines[1].startswith(b'eprint: stderr write failed: ') and len(lines[1]) > 30
        and lines[2] == b'after' and lines[3] == b'',
        'SIGPIPE ignored by the host: a failed stderr write raises a catchable `io` error naming eprint',
        'rc=%d\nstdout=%r\nsanitizer=%s' % (rc, out, san))
    # `type of eprint` first, so these two rows cannot pass on a build where
    # the name is undefined (that also exits 1 and also writes to fd 2).
    uncaught = write_prog(d, 'uncaught.eigs',
                          'print of (type of eprint)\n'
                          'eprint of "lost"\n'
                          'print of "unreached"\n')
    rc, out, san = closed_pipe_stderr(uncaught, True)
    row(not san and rc == 1 and out == b'builtin\n',
        'SIGPIPE ignored by the host: an uncaught failed eprint stops the program with exit status 1, no sanitizer report',
        'rc=%d\nstdout=%r\nsanitizer=%s' % (rc, out, san))
    rc, out, san = closed_pipe_stderr(uncaught, False)
    row(not san and rc == -signal.SIGPIPE and out == b'builtin\n',
        'SIGPIPE at the default disposition: the failed eprint delivers SIGPIPE, the runtime does not ignore it',
        'rc=%d\nstdout=%r\nsanitizer=%s' % (rc, out, san))

    # 11. Fail closed in sandbox_run: eprint is not on the sandbox allowlist.
    sbx = write_prog(d, 'sbx.eigs',
                     'r is sandbox_run of ["eprint of 1"]\n'
                     'print of [r.ok, r.error.kind]\n')
    rc, out, err = run_split(sbx)
    row(rc == 0 and out == b'[false, "sandbox"]\n' and err == b'',
        'sandbox_run refuses eprint (fail-closed allowlist), writing nothing to stderr',
        'rc=%d\nstdout=%r\nstderr=%r' % (rc, out, err))

    # 12. A worker eprints W lines while main keeps opening
    #     one window after another until the worker says it is done, so the
    #     two overlap for the worker's whole run. Every line must arrive.
    #     The worker signals even when eprint raises (or does not exist), so
    #     main's loop always ends; the caught kind then shows on stdout.
    W = 50000
    def overlap_prog(name, call):
        return write_prog(d, name,
                          'ch is channel of null\n'
                          'define work(n) as:\n'
                          '    local i is 0\n'
                          '    try:\n'
                          '        loop while i < n:\n'
                          '            eprint of f"w-{i}"\n'
                          '            i is i + 1\n'
                          '    catch e:\n'
                          '        print of ["worker", e.kind]\n'
                          '    send of [ch, "done"]\n'
                          '    return n\n'
                          'h is spawn of [work, %d]\n'
                          'loop while (try_recv of ch) == null:\n'
                          '    %s\n'
                          'thread_join of h\n'
                          'print of "done"\n' % (W, call))
    want_err = ''.join('w-%d\n' % i for i in range(W)).encode()
    def overlap_row(prog, what, args=()):
        try:
            r = subprocess.run([BIN] + list(args) + [prog], stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, env=env(), timeout=TIMEOUT)
        except subprocess.TimeoutExpired as exc:
            scan('overlap ' + label(prog, None), exc.stdout, exc.stderr)
            row(False, what, 'timed out after %ds; stdout=%r' % (TIMEOUT, (exc.stdout or b'')[:200]))
            return
        scan('overlap ' + label(prog, None), r.stdout, r.stderr)
        got = r.stderr.count(b'\n')
        row(r.returncode == 0 and r.stdout == b'done\n' and r.stderr == want_err,
            what,
            'rc=%d\nstdout=%r\nstderr lines=%d of %d\nstderr head=%r'
            % (r.returncode, r.stdout, got, W, r.stderr[:200]))
    overlap_row(overlap_prog('ov_tp.eigs', 'ok is try_parse of "x is ("'),
                "no worker eprint line is lost while main runs try_parse (%d of %d lines arrive)" % (W, W))
    overlap_row(overlap_prog('ov_sbx.eigs', 'r is sandbox_run of ["return 1"]'),
                "no worker eprint line is lost while main runs sandbox_run's source compile (%d of %d)" % (W, W))
    overlap_row(overlap_prog('ov_json.eigs', 'v is eval of "1"'),
                "no worker eprint line is lost while main parses eval source under --json (%d of %d)" % (W, W),
                ['--json'])

    # 13. Two threads parse at once. A later eprint still arrives and no
    #     parse diagnostic reached stderr.
    both = write_prog(d, 'both_tp.eigs',
                      'define tp(n) as:\n'
                      '    local i is 0\n'
                      '    loop while i < n:\n'
                      '        ok is try_parse of "x is ("\n'
                      '        i is i + 1\n'
                      '    return n\n'
                      'a is spawn of [tp, 20000]\n'
                      'b is spawn of [tp, 20000]\n'
                      'thread_join of a\n'
                      'thread_join of b\n'
                      'eprint of "after-join"\n'
                      'print of "done"\n')
    rc, out, err = run_split(both)
    row(rc == 0 and out == b'done\n' and err == b'after-join\n',
        'two threads in try_parse at once: a later eprint arrives and no parse diagnostic leaks',
        'rc=%d\nstdout=%r\nstderr bytes=%d head=%r' % (rc, out, len(err), err[:300]))

    # 14. A worker blocked in eprint must not stall another thread's window
    #     (#2694 review). fd 2 is a pipe nobody reads, so the worker's
    #     1000-byte lines fill it and its write blocks for good, as print's
    #     would on a full stdout. Main waits until the worker has written once,
    #     then opens the window S times and prints done. When eprint held the
    #     stderr mutex across its write, main's next window waited on that
    #     mutex forever and done never came. The row reads stdout until done
    #     arrives, then kills the process: with the worker still blocked, exit
    #     waits for it in handle_table_drain, as it does for a worker blocked
    #     in print. Sanitizer reports go to a log file (fd 2 is full).
    S = 2000
    def stall_prog(name, call):
        line = 'e' * 1000
        return write_prog(d, name,
                          'ch is channel of null\n'
                          'define flood(n) as:\n'
                          '    eprint of "%s"\n'
                          '    send of [ch, "started"]\n'
                          '    loop while true:\n'
                          '        eprint of "%s"\n'
                          '    return n\n'
                          'h is spawn of [flood, 0]\n'
                          'started is recv of ch\n'
                          'i is 0\n'
                          'loop while i < %d:\n'
                          '    %s\n'
                          '    i is i + 1\n'
                          'print of "done"\n' % (line, line, S, call))
    def stall_row(prog, what, args=()):
        reader, writer = os.pipe()
        san_dir = tempfile.mkdtemp(dir=d)
        e = env()
        for var in ('ASAN_OPTIONS', 'UBSAN_OPTIONS', 'TSAN_OPTIONS', 'LSAN_OPTIONS'):
            prior = e.get(var, '')
            e[var] = (prior + ':' if prior else '') + 'log_path=' + os.path.join(san_dir, 'report')
        out, why = b'', 'done did not arrive within %ds' % TIMEOUT
        p = subprocess.Popen([BIN] + list(args) + [prog], stdout=subprocess.PIPE,
                             stderr=writer, env=e)
        try:
            deadline = time.monotonic() + TIMEOUT
            while b'\n' not in out:
                left = deadline - time.monotonic()
                if left <= 0 or not select.select([p.stdout], [], [], left)[0]:
                    break
                chunk = os.read(p.stdout.fileno(), 4096)
                if not chunk:
                    why = 'stdout closed before a full line; rc=%r' % p.poll()
                    break
                out += chunk
            else:
                why = ''
        finally:
            p.kill()
            p.wait()
            p.stdout.close()
            os.close(writer)
            os.close(reader)
        reports = ''
        for name in sorted(os.listdir(san_dir)):
            with open(os.path.join(san_dir, name), 'rb') as f:
                reports += name + ':\n' + f.read().decode('utf-8', 'replace')
        scan('stall ' + label(prog, None), out)
        row(not why and not reports and out == b'done\n', what,
            '%s\nstdout=%r\nsanitizer=%s' % (why, out[:200], reports))
    stall_row(stall_prog('st_tp.eigs', 'ok is try_parse of "x is ("'),
              'a worker blocked in eprint on a full stderr pipe does not stall main\'s try_parse (%d calls)' % S)
    stall_row(stall_prog('st_sbx.eigs', 'r is sandbox_run of ["return 1"]'),
              'a worker blocked in eprint on a full stderr pipe does not stall main\'s sandbox_run compile (%d calls)' % S)
    stall_row(stall_prog('st_json.eigs', 'v is eval of "1"'),
              'a worker blocked in eprint on a full stderr pipe does not stall main\'s eval parse under --json (%d calls)' % S,
              ['--json'])

    # 15. The worker starts writing during one long try_parse. A write
    #     that blocked the parser only inside its window used to escape
    #     the preceding rows, where the pipe could fill before any parse.
    line = 'e' * 1000
    during_parse = write_prog(d, 'st_muted.eigs',
                       'ch is channel of null\n'
                       'define flood(n) as:\n'
                       '    go is recv of ch\n'
                       '    usleep of 10000\n'
                       '    loop while true:\n'
                       '        eprint of "%s"\n'
                       '    return n\n'
                       'src is "x is 1\\n"\n'
                       'k is 0\n'
                       'loop while k < 16:\n'
                       '    src is src + src\n'
                       '    k is k + 1\n'
                       'h is spawn of [flood, 0]\n'
                       'send of [ch, "go"]\n'
                       'ok is try_parse of src\n'
                       'print of "done"\n' % line)
    stall_row(during_parse, 'a worker blocked on a full stderr pipe during a long try_parse '
              'does not stall that try_parse')

    writers_row(d, False)
    writers_row(d, True)

want_scans = SCANS_DECLARED if sys.platform.startswith('linux') else SCANS_DECLARED - 2
finish(DECLARED, want_scans)
