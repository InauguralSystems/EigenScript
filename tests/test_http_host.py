#!/usr/bin/env python3
"""#2386: the HTTP Host contract, checked with raw requests over a socket.

Expected answers come from the decision's RFC/Go table, not the runtime.
--row selects one group for the one-time branch-removal checks.
"""
import argparse
import json
import os
from pathlib import Path
import tempfile

from test_http_door import ROOT, count_of, exchange, require, route, server

MISSING = b'missing required Host header'
DUPLICATE = b'too many Host headers'
MALFORMED = b'malformed Host header'


def request(fields=b'', version=b'1.1', path=b'/f', method=b'GET', tail=b''):
    return method + b' ' + path + b' HTTP/' + version + b'\r\n' + fields + b'\r\n' + tail


def check(port, data, status, reason=None, way=0, cuts=None):
    answer = exchange(port, data, way=way, cuts=cuts)
    require(answer is not None and answer[0] == status,
            f'{data!r}: expected {status}, got {answer!r}')
    if reason is not None:
        require(answer[2] == reason and answer[1].get(b'content-type') == [b'text/plain'],
                f'{data!r}: wrong refusal body/type {answer!r}')


def missing(port):
    # The four rows of the issue's table, in each spelling of the field.
    for name in (b'Host', b'host', b'HOST'):
        check(port, request(name + b': h\r\n'), 200)
        check(port, request(), 400, MISSING)
        check(port, request(version=b'1.0'), 200)
    # A similarly named field is not Host, nor can a body supply it.
    check(port, request(b'Host-Other: h\r\n'), 400, MISSING)
    check(port, request(b'Content-Length: 8\r\n', tail=b'Host: h\n'), 400, MISSING)
    # CONNECT is exempt. Its authority target has no registered route.
    check(port, request(path=b'h:1', method=b'CONNECT'), 404)


def duplicate(port):
    for version in (b'1.0', b'1.1'):
        for a in (b'Host', b'host', b'HOST'):
            for b in (b'Host', b'host', b'HOST'):
                check(port, request(a + b': h\r\n' + b + b': other\r\n', version), 400, DUPLICATE)
    check(port, request(b'Host:\r\nHost:\r\n'), 400, DUPLICATE)
    check(port, request(b'Host: h\r\nHost: h\r\n', path=b'h:1', method=b'CONNECT'), 400, DUPLICATE)


def malformed(port):
    for name in (b'Host', b'host', b'HOST'):
        check(port, request(name + b': a b\r\n'), 400, MALFORMED)
        check(port, request(name + b': a b\r\n', version=b'1.0'), 400, MALFORMED)
        check(port, request(name + b':\r\n'), 200)
        check(port, request(name + b': h:99999x\r\n'), 200)
    check(port, request(b'Host: a b\r\n', path=b'h:1', method=b'CONNECT'), 400, MALFORMED)
    # Go's ValidHostHeader byte set, with all other bytes checked between
    # two letters so leading/trailing field whitespace cannot hide them.
    legal = b"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!$%&'()*+,-.:;=[]_~"
    for byte in range(256):
        fields = b'Host: a' + bytes([byte]) + b'b\r\n'
        if byte in legal:
            check(port, request(fields), 200)
        elif byte in (9, 32) or byte >= 33 and byte != 127:
            check(port, request(fields), 400, MALFORMED)
        else:
            # llhttp refuses forbidden controls before the Host rule.
            check(port, request(fields), 400)
    # OWS belongs to the field syntax, not the host value (as in Go).
    for value in (b' \t', b'\th \t', b'h\t', b' h '):
        check(port, request(b'Host:' + value + b'\r\n'), 200)


def fragmented(port):
    # Byte-at-a-time transport splits both field names and values, including
    # the distinction between internal and trailing whitespace.
    for fields, status, reason in (
            (b'HoSt: h\r\n', 200, None),
            (b'HoSt: h\r\nhOsT: x\r\n', 400, DUPLICATE),
            (b'Host: a\tb\r\n', 400, MALFORMED),
            (b'Host: h\t \r\n', 200, None)):
        check(port, request(fields), status, reason, way=2)
    # Delays keep the two field-name/value boundaries in separate reads;
    # byte-at-a-time send calls alone can be coalesced by the socket stack.
    for value, status, reason in ((b'a\tb', 400, MALFORMED), (b'h\t ', 200, None)):
        data = request(b'Host: ' + value + b'\r\n')
        check(port, data, status, reason, way=3,
              cuts=(data.index(b'Host') + 2, data.index(b'\t') + 1))
    # A trailer named Host is not a second head field.
    check(port, request(b'Host: h\r\nTransfer-Encoding: chunked\r\n',
                        method=b'POST', tail=b'0\r\nHost: other\r\n\r\n'), 200)


def before_body(port):
    # A complete head must be refused without waiting for the promised body
    # or a client half-close (which would trigger the incomplete-body rule).
    for fields, reason in ((b'', MISSING), (b'Host: h\r\nHost: x\r\n', DUPLICATE),
                           (b'Host: a b\r\n', MALFORMED)):
        answer = exchange(port, request(fields + b'Content-Length: 100\r\n', method=b'POST'),
                          keep_open=True, wait=5)
        require(answer and answer[0] == 400 and answer[2] == reason,
                f'head refusal waits for body: {answer!r}')


def no_effects(port):
    # Check both counters after all invalid requests: no route or auth
    # source ran. Static responses likewise must not escape the door.
    before = count_of(port)
    for path in (b'/f', b'/authed', b'/s/f.txt'):
        for fields, reason in ((b'', MISSING), (b'Host: h\r\nHOST: x\r\n', DUPLICATE),
                               (b'Host: a b\r\n', MALFORMED)):
            check(port, request(fields, path=path), 400, reason)
    require(count_of(port) == before, f'refused requests ran code: {before} -> {count_of(port)}')


ROWS = (missing, duplicate, malformed, fragmented, before_body, no_effects)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('binary', nargs='?', default=os.environ.get('EIGS_BIN', ROOT / 'src/eigenscript'))
    parser.add_argument('--row', choices=[row.__name__ for row in ROWS])
    args = parser.parse_args()
    binary = str(Path(args.binary).resolve())
    passed = failed = 0
    with tempfile.TemporaryDirectory(prefix='eigs-http-host-') as temp:
        folder = Path(temp)
        static = folder / 'static'
        static.mkdir()
        (static / 'f.txt').write_text('static-2386')
        code = 'shared_incr of ["served", 1]\n"hit-2386"'
        routes = ''.join(route(m, '/f', code) for m in ('GET', 'POST'))
        routes += route('GET', '/authed', code, authed=True)
        auth = 'shared_incr of ["auth", 1]\n""'
        extra = 'shared_set of ["served", 0]\nshared_set of ["auth", 0]\n'
        extra += 'shared_set of ["require_auth", ' + json.dumps(auth) + ']\n'
        extra += 'http_static of ["/s", ' + json.dumps(str(static)) + ']\n'
        with server(binary, folder / 'server', routes=routes, extra=extra) as port:
            # Prove both side-effect paths work before using their counters.
            check(port, request(b'Host: h\r\n', path=b'/authed'), 200)
            check(port, request(b'Host: h\r\n', path=b'/s/f.txt'), 200)
            require(count_of(port) == (1, 1), f'counter setup: {count_of(port)}')
            for row in ROWS:
                if args.row and row.__name__ != args.row:
                    continue
                try:
                    row(port)
                    passed += 1
                    print(f'  PASS: {row.__name__}', flush=True)
                except AssertionError as exc:
                    failed += 1
                    print(f'  FAIL: {row.__name__}: {exc}', flush=True)
    print(f'HTTP_HOST: {passed} passed, {failed} failed')
    return int(failed != 0)


if __name__ == '__main__':
    raise SystemExit(main())
