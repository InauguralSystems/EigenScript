"""Live route registration contract (#2819), including authenticated routes."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile

from test_http_door import clean, exchange, require, server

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
        want = ['value', f"{who}: path '{path}' {reason}"]
        require(result.returncode == 0 and not result.stderr and result.stdout.startswith('['),
                f'rc={result.returncode} stdout={result.stdout!r} stderr={result.stderr!r}; want {want!r}')
        require(json.loads(result.stdout) == want, f'got {result.stdout!r}, want {want!r}')


def fetch(who, source, cases):
    with tempfile.TemporaryDirectory(prefix='route-paths-') as directory:
        # A successful auth source returns the empty string; both registration
        # entry points must have the same validation and remain usable.
        extra = 'shared_set of ["require_auth", "\\"\\""]\n'
        with server(EIGS, Path(directory), routes=source, extra=extra) as port:
            for path, status, body in cases:
                data = b'GET ' + path.encode() + b' HTTP/1.1\r\nHost: h\r\n\r\n'
                answer = exchange(port, data)
                require(answer and answer[0] == status and answer[2] == body.encode(),
                        f'{who} {path}: got {answer!r}, want {(status, body)!r}')


for who in ['http_route', 'http_route_authed']:
    for path in ['', 'rel']:
        row(f'{who}-absolute-{path!r}', lambda w=who, p=path:
            refusal(w, p, "must be nonempty and begin with '/'"))
    row(f'{who}-connect-authority', lambda w=who:
        refusal(w, 'h:443', "must be nonempty and begin with '/'", method='CONNECT'))
    byte_reason = "must not contain '?', '#', bytes at or below 0x20, or 0x7F"
    for path in ['/q?x', '/h#x', '/s p', '/s\x7fp']:
        row(f'{who}-bytes-{path!r}', lambda w=who, p=path: refusal(w, p, byte_reason))

    def controls(who=who):
        # NUL cannot be represented by strings yet (#2740).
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
