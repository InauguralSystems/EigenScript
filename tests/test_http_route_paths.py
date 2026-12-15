"""Live route registration contract (#2819), including authenticated routes."""
import json
import socket
from http_readiness import recv_http
from pathlib import Path
import subprocess
import sys
import tempfile

from test_http_door import clean, count_of, exchange, require, route, server

ROOT = Path(__file__).resolve().parents[1]
EIGS = str(Path(sys.argv[1]).resolve()) if len(sys.argv) > 1 else str(ROOT / 'src/eigenscript')
PASS = FAIL = 0


def row(name, work):
    global PASS, FAIL
    try:
        work()
    except Exception as exc:
        FAIL += 1
        print(f'FAIL: {name}: {exc}', flush=True)
    else:
        PASS += 1
        print(f'PASS: {name}', flush=True)


def literal(text):
    # EigenScript does not implement JSON's unicode escape spelling.
    return json.dumps(text).replace('\\u007f', '\x7f')


def registration(who, path, body='route-ok', method='GET'):
    return f'{who} of [{literal(method)}, {literal(path)}, {literal(body)}]\n'


def program(folder, source):
    path = folder / 'case.eigs'
    path.write_text(source)
    result = subprocess.run([EIGS, '--lint', '--json', str(path)], capture_output=True,
                            text=True, timeout=10)
    require(result.returncode == 0 and result.stdout.strip() == '[]' and not result.stderr,
            f'lint rc={result.returncode}: {result.stdout}{result.stderr}')
    return path


def refusal(who, path, reason, expression=None, method='GET'):
    with tempfile.TemporaryDirectory(prefix='route-refusal-') as directory:
        source = registration(who, path, method=method) if expression is None else expression
        script = program(Path(directory), 'try:\n' + '    ' + source +
                         '    print of "REGISTERED"\ncatch e:\n'
                         '    print of (json_encode of [e.kind, e.message])\n')
        result = subprocess.run([EIGS, str(script)], capture_output=True, text=True, timeout=10)
        clean(result.stdout + result.stderr)
        want = ['value', f"{who}: path '{path}' {reason}" if reason else
                f"{who}: unknown HTTP method '{method}'"]
        require(result.returncode == 0 and not result.stderr and result.stdout.startswith('['),
                f'rc={result.returncode} stdout={result.stdout!r} stderr={result.stderr!r}; want {want!r}')
        require(json.loads(result.stdout) == want, f'got {result.stdout!r}, want {want!r}')


def fetch(who, source, cases, auth=literal('""')):
    with tempfile.TemporaryDirectory(prefix='route-paths-') as directory:
        extra = f'shared_set of ["require_auth", {auth}]\n'
        with server(EIGS, Path(directory), routes=source, extra=extra) as port:
            for path, status, body in cases:
                data = b'GET ' + path.encode() + b' HTTP/1.1\r\nHost: h\r\n\r\n'
                answer = exchange(port, data)
                require(answer and answer[0] == status and answer[2] == body.encode(),
                        f'{who} {path}: got {answer!r}, want {(status, body)!r}')


METHODS = ('GET', 'HEAD', 'POST', 'PUT', 'PATCH', 'DELETE', 'OPTIONS')


def dispatch():
    with tempfile.TemporaryDirectory(prefix='method-') as tmp:
        folder = Path(tmp)
        (folder / 'file').write_text('file')
        (folder / 'secret').write_text('private')
        (folder / 'up').write_text('GET')
        (folder / 'a.txt').write_text('shadowed')
        auth = 'shared_incr of ["auth", 1]\nif (http_request_header of "x-key") == ["yes"]:\n    return ""\n"deny"'
        source = ('http_cors of "*"\n' +
                  'shared_set of ["require_auth", ' + json.dumps(auth) + ']\n' +
                  f'http_static of ["/s", "{folder}"]\n' +
                  route('POST', '/s/secret', '"ok"', True) +
                  route('POST', '/auth', 'shared_incr of ["served", 1]\n"ok"', True))
        routes = {'/p': ['POST'], '/g': ['GET'], '/b': ['POST', 'GET'],
                  '/s/up': ['POST'], '/s/a.txt': ['GET'], '/h': ['HEAD'],
                  '/hg': ['GET', 'HEAD'], '/o': ['OPTIONS']}
        for path, methods in routes.items():
            for method in methods:
                source += registration('http_route', path, method, method)
        for who in ('http_route', 'http_route_authed'):
            for method in METHODS:
                source += registration(who, '/' + who, method=method)
        with server(EIGS, folder, routes=source) as port:
            def ask(method, path, key=False):
                header = 'X-Key: yes\r\n' if key else ''
                with socket.create_connection(('127.0.0.1', port), 3) as peer:
                    peer.sendall(f'{method} {path} HTTP/1.1\r\nHost: h\r\n{header}\r\n'.encode())
                    return recv_http(peer, head=method == 'HEAD')

            for method, status in [('GET', 405), ('HEAD', 405), ('OPTIONS', 204)]:
                got = ask(method, '/s/secret')
                require(got.status == status and got.headers.get('allow') == ['OPTIONS, POST'], repr(got))
            checks = 0
            for path in [*routes, '/none', '/s/file', '/auth']:
                registered = set(routes.get(path, []))
                if path == '/auth':
                    registered.add('POST')
                supported = registered.copy()
                if path.startswith('/s/'):
                    supported.add('GET')
                if 'GET' in supported:
                    supported.add('HEAD')
                if supported:
                    supported.add('OPTIONS')
                allow = [', '.join(sorted(supported))]
                for key in ([False, True] if path == '/auth' else [False]):
                    for method in METHODS:
                        got = ask(method, path, key)
                        checks += 1
                        label = f'{method} {path} key={key}: {got}'
                        if not supported:
                            status = 404
                        elif method not in supported:
                            status = 405
                        elif method == 'OPTIONS' and method not in registered:
                            status = 204
                        elif path == '/auth' and not key:
                            status = 401
                        else:
                            status = 200
                        require(got.status == status, label)
                        require(got.headers.get('allow') == (allow if status in (204, 405) else None), label)
                        cors = allow if status == 204 else ['GET, POST, OPTIONS']
                        require(got.headers.get('access-control-allow-methods') == cors, label)
                        require(got.headers.get('x-door') == ['2370'], label)
                        if method == 'HEAD' or status == 204:
                            require(not got.body, label)
                        elif status == 405:
                            require(got.body == b'{"error": "method_not_allowed"}', label)
                        if status == 200:
                            handler = method if method in registered else 'GET'
                            body = {'/auth': 'ok', '/s/file': 'file'}.get(path, handler)
                            require(got.headers.get('content-length') == [str(len(body))], label)
                            if method != 'HEAD':
                                require(got.body == body.encode(), label)
            require(checks == 84, f'method matrix: {checks}')
            require(count_of(port) == (1, 2), 'unexpected route or auth executions')
            star = ask('OPTIONS', '*')
            require(star.status == 204 and 'allow' not in star.headers, repr(star))
            require(ask('GET', '/s/missing').status == 404, 'missing static file')


def static_precedence():
    with tempfile.TemporaryDirectory(prefix='route-static-') as tmp:
        folder = Path(tmp)
        (folder / 'dir').mkdir()
        (folder / 'dir' / 'a.txt').write_text('static')
        # Give case-sensitive runners the same file under both spellings.
        alias = folder / 'dir' / 'A.TXT'
        if not alias.exists():
            alias.hardlink_to(folder / 'dir' / 'a.txt')
        source = (f'http_static of ["/s", {literal(tmp)}]\n' +
                  route('GET', '/s/dir/a.txt', '"handler"', True))
        fetch('static precedence', source, [
            ('/s/dir/a.txt', 401, 'deny'),
            ('/s/dir/A.TXT', 404, '{"error": "not_found"}'),
            ('/s/./dir/a.txt', 404, '{"error": "not_found"}'),
            ('/s/dir/./a.txt', 404, '{"error": "not_found"}'),
        ], auth=literal('"deny"'))


def auth_guard(auth, status, body):
    source = route('GET', '/private', '"handler"', True)
    fetch('auth', source, [('/private', status, body)], auth=auth)


row('static-precedence', static_precedence)
row('auth-source-nul', lambda: auth_guard(
    literal('""') + ' + (chr of 0) + "junk"', 500,
    '{"error": "require_auth not defined or not callable"}'))
row('auth-result-nul', lambda: auth_guard(literal('(chr of 0) + "deny"'), 401, '\x00deny'))
row('method-dispatch', dispatch)
for who in ['http_route', 'http_route_authed']:
    for bad in ('get', 'FROB'):
        row(f'{who}-method-{bad}', lambda w=who, m=bad: refusal(w, '/ok', None, method=m))
    for path in ['', 'rel']:
        row(f'{who}-absolute-{path!r}', lambda w=who, p=path:
            refusal(w, p, "must be nonempty and begin with '/'"))
    row(f'{who}-connect-authority', lambda w=who:
        refusal(w, 'h:443', "must be nonempty and begin with '/'", method='CONNECT'))
    byte_reason = "must not contain '?', '#', bytes at or below 0x20, or 0x7F"
    for path in ['/q?x', '/h#x', '/s p', '/s\x7fp']:
        row(f'{who}-bytes-{path!r}', lambda w=who, p=path: refusal(w, p, byte_reason))

    def controls(who=who):
        # NUL is rejected separately from other control bytes.
        for byte in range(1, 0x20):
            source = f'{who} of ["GET", "/s" + (chr of {byte}) + "p", "body"]\n'
            refusal(who, '/s' + chr(byte) + 'p', byte_reason, expression=source)
    row(f'{who}-all-controls', controls)

    for path, segment in [('/a/../b', '..'), ('/a/./b', '.'),
                          ('/a/%2e%2e/b', '%2e%2e')]:
        row(f'{who}-dot-{path}', lambda w=who, p=path, s=segment: refusal(w, p,
            f"must not hold a '.' or '..' segment (found '{s}')"))
    for path in ['/a//b', '//a', '/a//', '//']:
        row(f'{who}-empty-segment-{path}', lambda w=who, p=path:
            refusal(w, p, "must not hold an empty segment ('//')"))

    def dot_spellings(who=who):
        dots = ['.', '%2e', '%2E']
        for segment in dots + [a + b for a in dots for b in dots]:
            for path in ['/' + segment, '/a/' + segment + '/', '/a/' + segment + '/b']:
                refusal(who, path,
                    f"must not hold a '.' or '..' segment (found '{segment}')")
    row(f'{who}-all-dot-spellings', dot_spellings)

    for path in ['/', '/ok', '/a.b', '/..a', '/a..', '/...', '/%2e%2e%2e', '/a%2eb']:
        row(f'{who}-legal-{path}', lambda w=who, p=path:
            fetch(w, registration(w, p), [(p, 200, 'route-ok')]))
    row(f'{who}-trailing-slash-distinct', lambda w=who: fetch(w,
        registration(w, '/a', 'plain') + registration(w, '/a/', 'slash'),
        [('/a', 200, 'plain'), ('/a/', 200, 'slash')]))

    # #2821: only the query is stripped before matching the registered path.
    def literal_request(who=who):
        miss = '{"error": "not_found"}'
        fetch(who, registration(who, '/ok'),
              [('/ok?q=1', 200, 'route-ok'), ('/x/../ok', 404, miss),
               ('/./ok', 404, miss), ('//ok', 404, miss)])
    row(f'{who}-literal-request', literal_request)

    def atomic(who=who):
        source = 'try:\n    ' + registration(who, '/a//b') + \
                 'catch e:\n    print of e.kind\n' + registration(who, '/ok')
        fetch(who, source, [('/ok', 200, 'route-ok'),
                            ('/a//b', 404, '{"error": "not_found"}')])
    row(f'{who}-refusal-registers-nothing', atomic)

print(f'ROUTE_PATHS: {PASS} passed, {FAIL} failed', flush=True)
sys.exit(1 if FAIL else 0)
