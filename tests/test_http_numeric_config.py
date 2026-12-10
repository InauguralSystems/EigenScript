#!/usr/bin/env python3
"""HTTP numeric configuration contracts (#2389, #2761).

The expected grammar comes from the recorded decisions, independently of C.
--group and --value allow one-time old-reader mutation proofs.
"""
import argparse
import json
import os
from pathlib import Path
import socket
import subprocess
import tempfile
import time

from http_readiness import pick_port
from test_http_fetch import clean, lint_program, program, run_calls, expect_error, Peer, Plan, response, expect_answer, answer_reference

ROOT = Path(__file__).resolve().parents[1]
SERVER = ('EIGS_HTTP_MAX_BODY', 'EIGS_HTTP_MAX_BODY_TOTAL', 'EIGS_HTTP_MAX_HEAD',
          'EIGS_HTTP_MAX_CONN_PER_IP', 'EIGS_HTTP_HEADER_TIMEOUT',
          'EIGS_HTTP_HEADER_MIN_RATE', 'EIGS_HTTP_SHARED_MAX_BYTES')
ZERO = ('EIGS_HTTP_MAX_CONN_PER_IP', 'EIGS_HTTP_HEADER_MIN_RATE')
BAD = ('1e6', '16MiB', '5x', ' 6', '+6', '6.9', '0x10', 'abc', '-5',
       '99999999999999999999', '2147483648', '00000000001', '6 ', '\t6', '6\n')
PORT_BAD = ('18574x', ' 18574', '+18574', '18574.9', '1e4', 'abc', '0', '-5',
            '99999', '65536', '000001', '18574 ', '1\n')
SHARED = ('shared_set of ["key", 1]', 'shared_incr of ["key", 1]',
          'shared_get of "key"', 'shared_has of "key"',
          'shared_delete of "key"', 'shared_keys of null',
          'shared_size of null', 'shared_clear of null')


def env(extra):
    result = os.environ.copy()
    for name in (*SERVER, 'PORT', 'EIGS_HTTP_FETCH_MAX_BODY', 'EIGS_TRACE', 'EIGS_REPLAY'):
        result.pop(name, None)
    result.update(extra)
    return result


def rule(name):
    if name == 'PORT':
        return 'PORT must be 1 to 5 decimal digits from 1 to 65535'
    return f'{name} must be 1 to 10 decimal digits from {0 if name in ZERO else 1} to 2147483647'


def caught(expression):
    return ('try:\n    ' + expression + '\n    print of "ACCEPTED"\n'
            'catch e:\n    print of (json_encode of [e.kind, e.message])\n')


def run(binary, folder, source, extra, timeout=10):
    path = folder / 'numeric.eigs'
    path.write_text(source)
    lint_program(binary, path)
    proc = subprocess.run([binary, str(path)], cwd=ROOT, env=env(extra),
                          capture_output=True, timeout=timeout)
    clean(proc.stdout + proc.stderr)
    assert proc.returncode == 0 and not proc.stderr, (proc.returncode, proc.stdout, proc.stderr)
    return proc.stdout.decode().splitlines()


def no_listener(port):
    try:
        with socket.create_connection(('127.0.0.1', port), timeout=.2):
            return False
    except ConnectionRefusedError:
        return True


def refused_server(binary, folder, name, value, early_only=False):
    port = pick_port()
    functions = ('http_early_bind',) if early_only else ('http_early_bind', 'http_serve')
    # A second call must still raise: a failed cache initialization cannot turn
    # a retry into a successful start. Both entry points see the same rule.
    source = ''.join(caught(f'{fn} of {port}') for fn in functions for _ in range(2))
    # Keep the runtime alive after catching the errors: probing after normal
    # teardown would let a bind-then-raise regression pass vacuously.
    ready, stop = folder / 'ready', folder / 'stop'
    ready.unlink(missing_ok=True); stop.unlink(missing_ok=True)
    source += f'write_text of [{json.dumps(str(ready))}, "ready"]\n'
    source += f'loop while not (file_exists of {json.dumps(str(stop))}):\n    usleep of 1000\n'
    path = folder / 'numeric.eigs'
    path.write_text(source)
    lint_program(binary, path)
    proc = subprocess.Popen([binary, str(path)], cwd=ROOT, env=env({name: value}),
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    try:
        deadline = time.monotonic() + 2
        while not ready.exists() and proc.poll() is None and time.monotonic() < deadline:
            time.sleep(.005)
        assert ready.exists() and proc.poll() is None, f'{name}={value!r}: refusal did not reach the live-child probe'
        assert no_listener(port), f'{name}={value!r}: port {port} accepted a connection'
        stop.write_text('stop')
        stdout, stderr = proc.communicate(timeout=5)
        clean(stdout + stderr)
        assert proc.returncode == 0 and not stderr, (proc.returncode, stdout, stderr)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.communicate(timeout=5)
    got = stdout.decode().splitlines()
    want = [json.dumps(['value', f'{fn}: {rule(name)}'], separators=(',', ':'))
            for fn in functions for _ in range(2)]
    assert got == want, f'{name}={value!r}: {got!r}, wanted {want!r}'


def accepted_server(binary, folder, name, value):
    extra = {} if value is None else {name: value}
    got = run(binary, folder, 'print of (http_early_bind of 0)\n', extra)
    assert got[-1:] == ['bound'], f'{name}={value!r}: {got!r}'


def shared_refusal(binary, folder, value):
    # Test cold initialization on a worker as well as every operation on the
    # parent. The error latch belongs to the caller, not the pthread_once caller.
    source = 'define child() as:\n' + ''.join('    ' + line + '\n' for line in caught(SHARED[0]).splitlines())
    source += 'thread_join of (spawn of child)\n'
    source += ''.join(caught(expr) for expr in SHARED)
    got = run(binary, folder, source, {'EIGS_HTTP_SHARED_MAX_BYTES': value})
    funcs = ['shared_set'] + [expr.split()[0] for expr in SHARED]
    want = [json.dumps(['value', f'{fn}: {rule("EIGS_HTTP_SHARED_MAX_BYTES")}'], separators=(',', ':')) for fn in funcs]
    assert got == want, f'shared limit {value!r}: {got!r}'


def fetch_refusal(binary, folder, value):
    name = 'EIGS_HTTP_FETCH_MAX_BODY'
    # Keep a socket listening with no accept: no outbound attempt is allowed.
    with socket.socket() as peer:
        peer.bind(('127.0.0.1', 0)); peer.listen(); peer.settimeout(.03)
        url = f'http://127.0.0.1:{peer.getsockname()[1]}/'
        source = caught('http_fetch of {"url": ' + json.dumps(url) + '}')
        source += caught('http_post of [' + json.dumps(url) + ', "{}", "body"]')
        tape = folder / 'config.tape'
        recorded = run(binary, folder, source, {name: value, 'EIGS_TRACE': str(tape)})
        want = [json.dumps(['value', f'{fn}: {rule(name)}'], separators=(',', ':')) for fn in ('http_fetch', 'http_post')]
        assert recorded == want, f'fetch limit {value!r}: {recorded!r}'
        try:
            connection, _ = peer.accept(); connection.close()
        except socket.timeout:
            pass
        else:
            raise AssertionError('invalid fetch configuration attempted network I/O')
        # No variable in replay. Reading the tape must reproduce both errors.
        replayed = run(binary, folder, source, {'EIGS_REPLAY': str(tape)})
        assert replayed == recorded, f'fetch replay {value!r}: {replayed!r}'


def fetch_valid(binary, folder, value):
    extra = {} if value is None else {'EIGS_HTTP_FETCH_MAX_BODY': value}
    wire = response(b'x')
    with Peer([Plan(wire)]) as peer:
        got = run_calls(binary, folder, [{'url': peer.url + '/'}], extra)[0]
        expect_answer(got, answer_reference(wire))


def port_valid(binary, folder, value):
    port = pick_port()
    setting = str(port) if value == 'override' else value
    # A distinct, known-free default means the override's chosen port is visible.
    default = pick_port()
    while default == port:
        default = pick_port()
    extra = {} if setting is None else {'PORT': setting}
    want = port if value == 'override' else default
    got = run(binary, folder, f'print of (http_early_bind of {default})\n', extra)
    assert f'Port {want} bound (startup requests receive 503; optional liveness only)' in got, got
    assert got[-1:] == ['bound'], got


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', nargs='?', default=str(ROOT / 'src/eigenscript'))
    parser.add_argument('--group', choices=('all', 'limits', 'port', 'shared', 'fetch'), default='all')
    parser.add_argument('--value')
    parser.add_argument('--early-only', action='store_true')
    args = parser.parse_args()
    binary = str(Path(args.binary).resolve())
    jobs = []
    if args.group in ('all', 'limits'):
        for name in SERVER:
            values = (args.value,) if args.value is not None else BAD + (() if name in ZERO else ('0',))
            for value in values:
                jobs.append((f'{name} refuses {value!r}', lambda folder, n=name, v=value: refused_server(binary, folder, n, v, args.early_only)))
            if args.value is None:
                for value in (None, '', '1', '2147483647', '0000000001') + (('0',) if name in ZERO else ()):
                    jobs.append((f'{name} accepts {value!r}', lambda folder, n=name, v=value: accepted_server(binary, folder, n, v)))
    if args.group in ('all', 'port'):
        for value in ((args.value,) if args.value is not None else PORT_BAD):
            jobs.append((f'PORT refuses {value!r}', lambda folder, v=value: refused_server(binary, folder, 'PORT', v, args.early_only)))
        if args.value is None:
            for value in (None, '', 'override'):
                jobs.append((f'PORT accepts {value!r}', lambda folder, v=value: port_valid(binary, folder, v)))
    if args.group in ('all', 'shared'):
        for value in ((args.value,) if args.value is not None else BAD + ('0',)):
            jobs.append((f'all shared calls refuse {value!r}', lambda folder, v=value: shared_refusal(binary, folder, v)))
    if args.group in ('all', 'fetch'):
        for value in ((args.value,) if args.value is not None else BAD + ('0',)):
            jobs.append((f'fetch/post refuse and replay {value!r}', lambda folder, v=value: fetch_refusal(binary, folder, v)))
        if args.value is None:
            for value in (None, '', '1', '2147483647', '0000000001'):
                jobs.append((f'fetch accepts {value!r}', lambda folder, v=value: fetch_valid(binary, folder, v)))
    passed = failed = 0
    with tempfile.TemporaryDirectory(prefix='eigs-http-numeric-') as tmp:
        for i, (label, job) in enumerate(jobs):
            folder = Path(tmp) / str(i); folder.mkdir()
            try:
                job(folder)
            except (AssertionError, OSError, subprocess.TimeoutExpired) as exc:
                print(f'FAIL: {label}: {exc}', flush=True); failed += 1
            else:
                print(f'PASS: {label}', flush=True); passed += 1
    print(f'HTTP_NUMERIC_CONFIG: {passed} passed, {failed} failed, {len(jobs)} checked')
    return int(failed != 0)


if __name__ == '__main__':
    raise SystemExit(main())
