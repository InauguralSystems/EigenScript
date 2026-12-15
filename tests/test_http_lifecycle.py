"""Exercise listener handoff, request storage and PostgreSQL over real sockets."""
import concurrent.futures
import contextlib
import http.client
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import tempfile
import time

host = '127.0.0.1'


def route(path, code):
    return 'http_route of ' + json.dumps(['GET', path, 'code', code]) + '\n'


@contextlib.contextmanager
def server(source='', early=False, **settings):
    env = dict(os.environ, EIGS_HTTP_BIND=host)
    env.pop('PORT', None)
    env.update(settings)
    with tempfile.TemporaryDirectory() as folder:
        script = Path(folder) / 'server.eigs'
        script.write_text(('http_early_bind of 0\n' if early else '') + source + 'http_serve of 0\n')
        with subprocess.Popen([binary, script], env=env, stdin=subprocess.PIPE,
                              stdout=subprocess.PIPE, text=True) as proc:
            try:
                for line in proc.stdout:
                    match = re.fullmatch(r'EigenScript HTTP server (listening on|accepting on pre-bound) ([0-9.]+):(\d+)\n', line)
                    if match:
                        assert match[2] == ('0.0.0.0' if mode == 'before' else host), line
                        assert match[1].startswith('accepting') == early
                        port = int(match[3])
                        assert 0 < port <= 65535
                        yield port, proc
                        return
                raise AssertionError('missing listener announcement')
            finally:
                proc.terminate()
                proc.wait(timeout=10)
                assert proc.returncode == -15, proc.returncode


def get(port, path='/'):
    client = http.client.HTTPConnection(host, port, timeout=15)
    try:
        client.request('GET', path)
        response = client.getresponse()
        data = response.read()
        assert response.status == 200, (response.status, data)
        return data
    finally:
        client.close()


def listeners():
    with tempfile.TemporaryDirectory() as folder:
        script = Path(folder) / 'invalid.eigs'
        for entry in ('http_early_bind', 'http_serve'):
            script.write_text(f'{entry} of 0\n')
            env = dict(os.environ, EIGS_HTTP_BIND='invalid', PORT='')
            result = subprocess.run([binary, script], env=env, timeout=10,
                                    capture_output=True, text=True)
            assert result.returncode and 'EIGS_HTTP_BIND' in result.stderr, result
    for early in (False, True):
        with server(route('/', '"ready"'), early) as (port, _):
            assert get(port) == b'ready'
            # A wildcard IPv4 socket also accepts this second loopback on Linux.
            # On Darwin add the actual non-loopback interface when available.
            addresses = {'127.0.0.2'}
            with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as probe:
                try:
                    probe.connect(('192.0.2.1', 9))
                    addresses.add(probe.getsockname()[0])
                except OSError:
                    pass
            for addr in addresses - {host}:
                with socket.socket() as peer:
                    peer.settimeout(3)
                    assert peer.connect_ex((addr, port)) != 0, addr
            for entry in ('http_early_bind', 'http_serve'):
                with tempfile.TemporaryDirectory() as folder:
                    script = Path(folder) / 'second.eigs'
                    script.write_text(f'{entry} of {port}\n')
                    env = dict(os.environ, EIGS_HTTP_BIND=host)
                    env.pop('PORT', None)
                    result = subprocess.run([binary, script], env=env, timeout=10,
                                            capture_output=True, text=True)
                    assert result.returncode and 'HTTP bind/listen' in result.stderr, result
            assert get(port) == b'ready'


def event(proc, name, charge):
    line = proc.stdout.readline()
    assert line == f'budget {name} {charge}\n', line


def release(proc):
    proc.stdin.write('+')
    proc.stdin.flush()


def budget():
    with server(EIGS_HTTP_MAX_BODY_TOTAL='82945') as (port, proc):
        with socket.create_connection((host, port), timeout=5) as sock:
            event(proc, 'allocated', 16384)
            release(proc)
            # A malformed chunk after real body data forces the linger path.
            sock.sendall(b'POST / HTTP/1.1\r\nHost: h\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\nZ\r\n')
            event(proc, 'linger', 16384)
            assert b' 400 ' in sock.recv(256)
            sock.shutdown(socket.SHUT_WR)
            release(proc)
            event(proc, 'closed', 0)
        with contextlib.ExitStack() as stack:
            for i in range(5):
                stack.enter_context(socket.create_connection((host, port), timeout=5))
                event(proc, 'allocated', (i + 1) * 16384)
            with socket.create_connection((host, port), timeout=5) as sixth:
                event(proc, 'refused', 81920)
                assert b' 503 ' in sixth.recv(256)
            for _ in range(5):
                release(proc)


def loan_boundaries():
    # Synchronize through the shared store so no intervening database loan
    # can clear the role before the owner observes it.
    source = """
db_connect of null
db_execute of "BEGIN; CREATE TEMP TABLE owner_probe (id bigint)"
original is db_query_value of "SELECT txid_current()"
define finish_transaction(tx) as:
    loop while not (shared_has of "resume"):
        usleep of 1000
    inserted is db_query_value of "INSERT INTO owner_probe VALUES (txid_current()) RETURNING id"
    committed is db_execute of "COMMIT"
    shared_set of ["intact", inserted == tx and committed == "ok"]
    loop while not (shared_has of "check_role"):
        usleep of 1000
    shared_set of ["restored", db_query_value of "SELECT current_user = session_user"]
spawn of [finish_transaction, original]
"""
    source += route('/borrow', """try:
    db_query_value of "SELECT 1"
catch e:
    return e.kind
"unexpected loan"
""")
    source += route('/role', 'db_execute of "SET ROLE pg_monitor"')
    for signal, result in [('resume', 'intact'), ('check_role', 'restored')]:
        source += route('/' + signal, f"""shared_set of ["{signal}", true]
loop while not (shared_has of "{result}"):
    usleep of 1000
shared_get of "{result}"
""")
    with server(source) as (port, _):
        assert get(port, '/borrow') == b'io'
        assert get(port, '/resume') == b'true'
        print('PASS: loan refused and owner committed the original transaction')
        assert get(port, '/role') == b'ok'
        assert get(port, '/check_role') == b'true'
        print('PASS: owner role restored on return')


def database():
    if mode == 'db':
        loan_boundaries()
    connect = 'conn is db_connect of null\n'
    source = '' if mode == 'before' else connect
    source += route('/', (connect if mode == 'before' else '') + 'db_query_value of "SELECT 42"')
    source += route('/pid', 'db_query_value of "SELECT pg_backend_pid()"')
    source += route('/many', 'db_query_json of ["SELECT $1::int AS x", 42]')
    source += route('/execute', 'db_execute of "SELECT pg_sleep(0.01)"')
    source += route('/private', connect + 'db_query_value of "SELECT pg_backend_pid()"')
    source += route('/drop', 'db_execute of "SELECT pg_terminate_backend(pg_backend_pid())"')
    source += route('/tx', 'db_execute of "BEGIN; CREATE TEMP TABLE loan_probe (i int)"')
    source += route('/clean', '''db_query_value of "SELECT to_regclass('pg_temp.loan_probe') IS NULL"''')
    with server(source) as (port, _):
        assert get(port) == b'42'
        if mode in ('before', 'after'):
            for _ in range(5):
                start = time.monotonic()
                for _ in range(50):
                    assert get(port) == b'42'
                print(round(50 / (time.monotonic() - start), 1), 'requests/s')
            return
        pid = int(get(port, '/pid'))
        assert int(get(port, '/private')) != pid
        assert get(port, '/tx') == b'ok'
        assert get(port, '/clean') == b'true'
        def query(i):
            path = ['/many', '/execute', '/pid'][i % 3]
            data = get(port, path)
            if path == '/many':
                assert json.loads(data) == [{'x': 42}], data
            else:
                assert data == (b'ok' if path == '/execute' else str(pid).encode()), data
        with concurrent.futures.ThreadPoolExecutor(8) as pool:
            list(pool.map(query, range(60)))
        client = http.client.HTTPConnection(host, port, timeout=10)
        client.request('GET', '/drop')
        assert client.getresponse().status == 500
        client.close()
        assert int(get(port, '/pid')) != pid


if __name__ == '__main__':
    binary, mode = sys.argv[1:]
    {'listeners': listeners, 'budget': budget, 'db': database,
     'before': database, 'after': database}[mode]()
    print('PASS:', mode)
