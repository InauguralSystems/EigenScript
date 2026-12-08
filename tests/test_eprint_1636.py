#!/usr/bin/env python3
"""#1636: `eprint of value` writes print's rendering to the open stderr stream.

Usage: test_eprint_1636.py <eigenscript>

Each check prints `PASS: <what>`, `FAIL: <what>` or `SKIP: <what>`, then one
summary line `eprint contract: P passed, F failed, S skipped (D declared)`.
Exit 0 only when nothing failed and P + S == D. A SKIP is allowed only off
Linux, for the one control that depends on Linux's /dev/stderr semantics.

The rows follow the decision comment on #1636 (2026-10-18):
  - stdout and stderr redirected separately each hold only their own lines;
  - `> log 2>&1` keeps alternating print/eprint lines in program order;
  - eprint does not open a pathname (a socket on fd 2 still receives it);
  - capture (EIGS_TRACE) and replay (EIGS_REPLAY) of the alternating program
    give the live run's separate and merged streams; replay re-executes eprint
    with the tape's values, as it re-executes print;
  - a failed stderr write raises `io` (caught: its kind; uncaught: exit 1),
    and the host's SIGPIPE disposition is left as inherited in both
    directions: default kills the process, ignored gives the `io` error.
"""
import json
import os
import signal
import socket
import subprocess
import sys
import tempfile

BIN = os.path.abspath(sys.argv[1])
DECLARED = 16
TIMEOUT = 30
passed = failed = skipped = 0
SAN = ('AddressSanitizer', 'LeakSanitizer', 'UndefinedBehaviorSanitizer',
       'ThreadSanitizer', 'runtime error:')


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
    return r.returncode, r.stdout, r.stderr


def run_merged(prog, log, extra_env=None, cwd=None):
    """The shell's own `> log 2>&1`: one open file description on fds 1 and 2."""
    e = env()
    if extra_env:
        e.update(extra_env)
    r = subprocess.run(['sh', '-c', '"$0" "$1" > "$2" 2>&1', BIN, prog, log],
                       env=e, cwd=cwd, timeout=TIMEOUT)
    with open(log, 'rb') as f:
        return r.returncode, f.read()


def clean(*streams):
    return not any(s in x.decode('utf-8', 'replace') for x in streams for s in SAN)


ALT_N = 40
ALT = ('for i in range of %d:\n'
       '    print of f"out-{i}"\n'
       '    eprint of f"err-{i}"\n' % ALT_N)
ALT_OUT = ''.join('out-%d\n' % i for i in range(ALT_N)).encode()
ALT_ERR = ''.join('err-%d\n' % i for i in range(ALT_N)).encode()
ALT_MERGED = ''.join('out-%d\nerr-%d\n' % (i, i) for i in range(ALT_N)).encode()

with tempfile.TemporaryDirectory() as d:
    # 1. The builtin/API surface lists it.
    api = subprocess.run([BIN, '--api', '--json'], stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, env=env(), timeout=TIMEOUT)
    try:
        names = json.loads(api.stdout)['builtins']
    except Exception as exc:  # report the tool's own words
        names = []
        api_detail = 'api parse: %s\n%s' % (exc, api.stderr.decode('utf-8', 'replace'))
    else:
        api_detail = 'eprint missing from --api --json builtins'
    row(api.returncode == 0 and 'eprint' in names,
        '`eigenscript --api --json` lists eprint as a builtin', api_detail)

    # 2. Separate redirection: each stream holds only its own lines.
    alt = write_prog(d, 'alt.eigs', ALT)
    rc, out, err = run_split(alt)
    row(rc == 0 and out == ALT_OUT and err == ALT_ERR and clean(out, err),
        'stdout and stderr redirected separately each hold only their own %d lines' % ALT_N,
        'rc=%d\nstdout=%r\nstderr=%r' % (rc, out[:200], err[:400]))

    # 3. `> log 2>&1`: complete expected order and bytes.
    rc, merged = run_merged(alt, os.path.join(d, 'alt.log'))
    row(rc == 0 and merged == ALT_MERGED,
        '`> log 2>&1` keeps %d alternating print/eprint lines in program order' % (2 * ALT_N),
        'rc=%d\nlog=%r' % (rc, merged[:400]))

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
            return p.returncode, out, b''.join(chunks)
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
    ok = (c_cap[0] == 0 and c_cap == c_rep and c_cap[2] == c_cap[1].replace(b'"out"', b'"err"')
          and c_live[2] != c_cap[2])
    row(ok, 'replay eprints the recorded clock value the capture eprinted (a live run differs)',
        'live=%r\ncapture=%r\nreplay=%r' % (c_live, c_cap, c_rep))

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
    def closed_pipe_stderr(prog, keep_ignored):
        reader, writer = os.pipe()
        os.close(reader)
        try:
            r = subprocess.run([BIN, prog], stdout=subprocess.PIPE, stderr=writer,
                               env=env(), timeout=TIMEOUT,
                               restore_signals=not keep_ignored)
        finally:
            os.close(writer)
        return r.returncode, r.stdout
    caught = write_prog(d, 'caught.eigs',
                        'try:\n'
                        '    eprint of "lost"\n'
                        'catch e:\n'
                        '    print of e.kind\n'
                        '    print of e.message\n'
                        'print of "after"\n')
    rc, out = closed_pipe_stderr(caught, True)
    lines = out.split(b'\n')
    row(rc == 0 and len(lines) == 4 and lines[0] == b'io'
        and lines[1].startswith(b'eprint: stderr write failed: ') and len(lines[1]) > 30
        and lines[2] == b'after' and lines[3] == b'',
        'SIGPIPE ignored by the host: a failed stderr write raises a catchable `io` error naming eprint',
        'rc=%d\nstdout=%r' % (rc, out))
    # `type of eprint` first, so these two rows cannot pass on a build where
    # the name is undefined (that also exits 1 and also writes to fd 2).
    uncaught = write_prog(d, 'uncaught.eigs',
                          'print of (type of eprint)\n'
                          'eprint of "lost"\n'
                          'print of "unreached"\n')
    rc, out = closed_pipe_stderr(uncaught, True)
    row(rc == 1 and out == b'builtin\n',
        'SIGPIPE ignored by the host: an uncaught failed eprint stops the program with exit status 1',
        'rc=%d\nstdout=%r' % (rc, out))
    rc, out = closed_pipe_stderr(uncaught, False)
    row(rc == -signal.SIGPIPE and out == b'builtin\n',
        'SIGPIPE at the default disposition: the failed eprint delivers SIGPIPE, the runtime does not ignore it',
        'rc=%d\nstdout=%r' % (rc, out))

    # 11. Fail closed in sandbox_run: eprint is not on the sandbox allowlist.
    sbx = write_prog(d, 'sbx.eigs',
                     'r is sandbox_run of ["eprint of 1"]\n'
                     'print of [r.ok, r.error.kind]\n')
    rc, out, err = run_split(sbx)
    row(rc == 0 and out == b'[false, "sandbox"]\n' and err == b'',
        'sandbox_run refuses eprint (fail-closed allowlist), writing nothing to stderr',
        'rc=%d\nstdout=%r\nstderr=%r' % (rc, out, err))

print('eprint contract: %d passed, %d failed, %d skipped (%d declared)'
      % (passed, failed, skipped, DECLARED), flush=True)
ok = failed == 0 and passed + skipped == DECLARED
if sys.platform.startswith('linux') and skipped:
    ok = False
sys.exit(0 if ok else 1)
