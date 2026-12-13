#!/usr/bin/env python3
"""Compare the byte codecs with Python, including malformed and non-UTF-8 data."""
import base64
import binascii
import json
from pathlib import Path
import random
import re
import subprocess
import sys
import tempfile
from urllib import parse


# Send bytes as integers in both directions. JSON strings cannot represent
# arbitrary byte strings, and decoding the result as UTF-8 would lose cases.
DRIVER = """\
import base64
import url

define octets(s) as:
    assert of [(type of s) == "str", "expected a byte string"]
    return [ord of s[i] for i in range of (len of s)]

functions is {
    "b64encode": base64.b64encode, "b64decode": base64.b64decode,
    "urlsafe_b64encode": base64.urlsafe_b64encode, "urlsafe_b64decode": base64.urlsafe_b64decode,
    "quote": url.quote, "quote_plus": url.quote_plus,
    "unquote": url.unquote, "unquote_plus": url.unquote_plus,
    "urlencode": url.urlencode, "parse_query": url.parse_query
}
loop while true:
    line is read_line of null
    if line == null:
        break
    [name, arg, mode] is json_decode of line
    if mode == "text" or mode == "pair":
        arg is str_from_bytes of arg
        if mode == "pair":
            arg is [[arg, arg]]
    elif mode == "buffer":
        arg is buf_from_list of arg
    try:
        if name == "quote_safe":
            answer is url.quote of [arg, ""]
        else:
            answer is functions[name] of arg
    catch err:
        print of (json_encode of [err.kind, octets of err.message])
        continue
    if name == "parse_query":
        assert of [(type of answer) == "list", "expected query pairs"]
        print of (json_encode of [[octets of item for item in p] for p in answer])
    else:
        print of (json_encode of (octets of answer))
"""

SEED = 2361
DRAWS = 1000
# Each text has 6 encoder calls, 5 reverse calls and 3 raw URL decoder
# calls. The two Base64 decoders also get a separate alphabet population.
TEXTS = 1 + 255 + DRAWS
MALFORMED = re.compile(rb"%(?![0-9A-Fa-f]{2})")


def query(text):
    pairs = parse.parse_qsl(text.decode("latin-1"), keep_blank_values=True, encoding="latin-1")
    return [[k.encode("latin-1"), v.encode("latin-1")] for k, v in pairs]


def raw_url(name, text):
    # urllib leaves malformed % escapes untouched. EigenScript refuses
    # them and reports the offending byte, including in query values.
    bad = MALFORMED.search(text)
    if bad:
        return "value", f"byte {bad.start()}"
    if b"%00" in text:  # #2740
        return "value", "NUL"
    if name == "parse_query":
        return query(text)
    if name == "unquote_plus":
        text = text.replace(b"+", b" ")
    return parse.unquote_to_bytes(text)


def decode64(name, text):
    if name == "urlsafe_b64decode":
        if b"+" in text or b"/" in text:
            return "value", ""
        text = text.translate(bytes.maketrans(b"-_", b"+/"))
    try:
        result = base64.b64decode(text, validate=True)
        return ("value", "NUL") if b"\0" in result else result  # #2740
    except binascii.Error:
        return "value", ""


def generated():
    rng = random.Random(SEED)
    texts = [b""] + [bytes([i]) for i in range(1, 256)]
    for _ in range(DRAWS):
        texts.append(bytes(rng.randrange(1, 256) for _ in range(rng.randrange(201))))
    for s in texts:
        for prefix, encode in (("", base64.b64encode), ("urlsafe_", base64.urlsafe_b64encode)):
            encoded = encode(s)
            yield prefix + "b64encode", s, encoded, "text"
            yield prefix + "b64decode", encoded, s, "text"
        quoted = parse.quote(s).encode()
        plus = parse.quote_plus(s).encode()
        form = parse.urlencode([(s, s)]).encode()
        yield "quote", s, quoted, "text"
        yield "quote_safe", s, parse.quote(s, safe="").encode(), "text"
        yield "quote_plus", s, plus, "text"
        yield "urlencode", s, form, "pair"
        yield "unquote", quoted, s, "text"
        yield "unquote_plus", plus, s, "text"
        yield "parse_query", form, [[s, s]], "text"
        for name in ("unquote", "unquote_plus", "parse_query"):
            yield name, s, raw_url(name, s), "text"
    alphabet = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789=-_+/ !\n"
    for _ in range(DRAWS):
        text = bytes(rng.choice(alphabet) for _ in range(rng.randrange(201)))
        for name in ("b64decode", "urlsafe_b64decode"):
            yield name, text, decode64(name, text), "text"


VALUE = ("value", "")
TYPE = ("type_mismatch", "")
FIXED = [
    ("b64encode", b"user:pass", b"dXNlcjpwYXNz", "text"),
    ("b64encode", [0, 97], b"AGE=", "list"),
    ("b64encode", [0, 97], b"AGE=", "buffer"),
    ("urlsafe_b64encode", [251, 255], b"-_8=", "buffer"),
    ("b64encode", [-1], VALUE, "list"),
    ("b64encode", [256], VALUE, "list"),
    ("b64encode", [0, 1.5], VALUE, "list"),
    ("b64encode", [1, "2"], TYPE, "list"),
    ("b64encode", 1, TYPE, "raw"),
    ("urlsafe_b64encode", None, TYPE, "raw"),
    ("b64decode", 1, TYPE, "raw"),
    ("urlsafe_b64decode", [], TYPE, "list"),
    ("b64decode", b"-_8=", VALUE, "text"),
    ("urlsafe_b64decode", b"+/8=", VALUE, "text"),
    ("b64decode", b"AGE=", ("value", "NUL"), "text"),  # #2740
    ("unquote", b"%00", ("value", "NUL"), "text"),  # #2740
    ("parse_query", b"a=%00", ("value", "NUL"), "text"),  # #2740
    ("unquote_plus", b"+%00", ("value", "NUL"), "text"),  # #2740
    ("urlsafe_b64decode", b"AGE=", ("value", "NUL"), "text"),  # #2740
    ("quote", [0, 255], b"%00%FF", "list"),
    ("quote_plus", [0, 32, 255], b"%00+%FF", "buffer"),
    ("quote", b"a b&c=d/+~*", b"a%20b%26c%3Dd/%2B~%2A", "text"),
    ("quote_safe", b"a b/c", b"a%20b%2Fc", "text"),
    ("quote_plus", b"a b&c=d/+~*", b"a+b%26c%3Dd%2F%2B~%2A", "text"),
    ("quote_plus", [False], TYPE, "list"),
    ("quote", [1000], VALUE, "list"),
    ("quote", [2.5], VALUE, "buffer"),
    ("quote", False, TYPE, "raw"),
    ("unquote", 1, TYPE, "raw"),
    ("unquote_plus", {}, TYPE, "raw"),
    ("parse_query", None, TYPE, "raw"),
    ("urlencode", [1], TYPE, "list"),
    ("urlencode", [["b"]], TYPE, "list"),
    ("urlencode", [[1, 2]], TYPE, "list"),
    ("urlencode", {"b": "1", "a": 2}, b"b=1&a=2", "raw"),
    ("urlencode", [["a b", "c&d"], ["e", "f+g~*"]], b"a+b=c%26d&e=f%2Bg~%2A", "raw"),
    ("urlencode", [["x", None]], TYPE, "raw"),
    ("urlencode", [["x", "1"], ["x", "2"]], b"x=1&x=2", "raw"),
]


def examples():
    yield from FIXED
    for name in ("b64decode", "urlsafe_b64decode"):
        for data in (b"YQ", b"YQ=", b"YQ==!!", b"Y Q==", b"YQ==\n", b"YQ==YQ=="):
            yield name, data, VALUE, "text"
        yield name, b"YR==", b"a", "text"
    for name in ("unquote", "unquote_plus", "parse_query"):
        for data in (b"%zz", b"%4", b"a%", b"a=%zz", b"a%20b+c%2b"):
            yield name, data, raw_url(name, data), "text"
    for data in (b"name=a%20b%26c&plus=e+f&state=x%3Dy", b"a=1&&b=2&", b"=x", b"b", b"k=1&k=2"):
        yield "parse_query", data, query(data), "text"


def check(row, actual):
    name, _, want, _ = row
    if isinstance(want, tuple):
        kind, detail = want
        if len(actual) == 2 and actual[0] == kind:
            message = bytes(actual[1]).decode("latin-1")
            if detail == "NUL":  # #2740
                return message == f"{name}: the decoded bytes hold a NUL byte, which text cannot carry"
            return message.startswith(name + ":") and (not detail or re.search(detail + r"\b", message))
        return False
    if name == "parse_query":
        return actual == [[list(k), list(v)] for k, v in want]
    return actual == list(want)


def main():
    print(f"Codec seed={SEED}", flush=True)
    cases = list(examples()) + list(generated())
    declared = len(FIXED) + 2 * 7 + 3 * 5 + 5 + TEXTS * 14 + DRAWS * 2
    with tempfile.TemporaryDirectory() as tmp:
        driver = Path(tmp) / "codecs.eigs"
        driver.write_text(DRIVER)
        data = "".join(json.dumps([name, arg, mode], default=list) + "\n"
                       for name, arg, _, mode in cases)
        proc = subprocess.run([sys.argv[1], driver], input=data.encode(), capture_output=True, timeout=180)
        if proc.returncode or proc.stderr:
            sys.exit(f"codec driver exited {proc.returncode}: {proc.stderr.decode(errors='replace')}")
    results = proc.stdout.splitlines()
    if len(results) != declared or len(cases) != declared:
        sys.exit(f"expected {declared} cases, generated {len(cases)}, received {len(results)}")
    compared = 0
    for row, line in zip(cases, results):
        if not check(row, json.loads(line)):
            sys.exit(f"{row!r}: received {line!r}")
        compared += 1
    if compared != declared:
        sys.exit(f"compared {compared} cases of {declared}")
    print(f"PASS: codec differential compared={compared}")


if __name__ == "__main__":
    main()
