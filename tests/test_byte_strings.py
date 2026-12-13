"""#1640 and #2740. Compare bytes outside the shell, including stdout and tapes."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
api = json.loads(subprocess.check_output([binary, '--api', '--json']))
names = set(api['builtins'])
for group in api['extensions'].values():
    names.update(group)

# Each expression must return the exact value or raise value before a C call.
cases = {
    'len': [('s', '3')], 'ord': [('z', '0')], 'chr': [('0', 'z')],
    'str': [('s', 's')], 'type': [('s', '"str"')],
    'substr': [('[s, 1, 2]', 'z + "b"')], 'char_at': [('[s, 1]', 'z')],
    'str_upper': [('s', '"A\\0B"')], 'str_lower': [('"A\\0B"', 's')],
    'trim': [('(" " + s + " ")', 's')],
    'split': [('[s, z]', '["a", "b"]'), ('[s, s]', '["", ""]')],
    'join': [('[[s, s], z]', 's + z + s')],
    'str_replace': [('[s, z, s]', '"a" + s + "b"'), ('[s, s, z]', 'z')],
    'index_of': [('[s, "b", 1]', '2'), ('[s, z]', '1'), ('[s, "a\\0c"]', '-1')],
    'secure_equals': [('[s, "a"]', 'false'), ('["a", s]', 'false')],
    'contains': [('[s, z]', 'true'), ('["a", s]', 'false')],
    'starts_with': [('[s, "a\\0"]', 'true'), ('["a", s]', 'false')],
    'ends_with': [('[s, "\\0b"]', 'true'), ('["a", s]', 'false')],
    'md5': [('s', json.dumps(hashlib.md5(b'a\0b').hexdigest()))],
    'sha256': [('s', json.dumps(hashlib.sha256(b'a\0b').hexdigest()))],
    'sort': [('([s, "a"])', '["a", s]')],
    'json_encode': [('s', json.dumps(json.dumps('a\0b')))],
    'json_decode': [('(json_encode of s)', 's'), ('s', None)],
    'json_path': [('[s, "a"]', None), ('["{}", s]', None)],
    'has_key': [('[{}, s]', None)], 'dict_set': [('[{}, s, 1]', None)],
    'dict_remove': [('[{}, s]', None)],
    'exec_capture': [('(["echo", s])', None), ('([s])', None)],
    'write_text': [('[s, "body"]', None)], 'write_bytes': [('[s, [1]]', None)],
    'tensor_save': [('[([1]), s]', None)], 'stream_open': [('[s, 1]', None)],
    'regex_replace': [('[s, "a", "b"]', None), ('["a", s, "b"]', None), ('["a", "a", s]', None)],
    'coalesce': [('[z, "fallback"]', 'z'), ('["", s]', 's')],
    'list_index_of': [('[[z, "a", s], s]', '2')],
    'list_contains': [('[[s], "a"]', 'false')],
    'json_build': [('[s, s]', '("{"+ (json_encode of s) + ": " + (json_encode of s) + "}")')],
    'sandbox_run': [('([s])', None)],
    'assert': [('[false, s]', None)],
}
for name in ('num env_get path_dir path_base path_ext try_parse eval mkdir ls load_file '
             'file_exists is_dir is_file file_sync dir_sync remove_file read_text read_bytes '
             'read_bytes_buf md5_file tensor_load store_open').split():
    cases[name] = [('s', None)]
for name in 'regex_match regex_find path_join rename scan_ints scan_int_tokens'.split():
    cases[name] = [('[s, "a"]', None), ('["a", s]', None)]

lines = [r'z is chr of 0', r's is "a" + z + "b"', r'assert of [s == "a\x00b" and s == "a\0b" and z == "\u{0}", "literals"]']
for name, rows in cases.items():
    assert name in names, name
    for i, (arg, expected) in enumerate(rows):
        expr = f'{name} of {arg}'
        if expected is None:
            lines.extend(['try:', '    ' + expr, '    throw of "unexpected success"',
                          'catch err:', f'    assert of [err.kind == "value", "{name} {i}"]'])
        else:
            lines.append(f'assert of [({expr}) == ({expected}), "{name} {i}"]')

lines.extend([
    'd is {"a": 1}',
    'builder is text_builder_new of null',
    'text_builder_append of [builder, s]',
    'text_builder_append_line of [builder, z]',
    r'assert of [(text_builder_to_string of builder) == "a\0b\0\n", "text builder"]',
    r'assert of [(json_path of ["{\"k\":\"a\\u0000b\"}", "k"]) == s, "json_path"]',
    r'assert of [(exec_capture of ["printf", "a\\0b"])[1] == s, "subprocess output"]',
    'try:', '    throw of s', 'catch payload:', '    assert of [payload == s, "throw"]',
])
for instruction in ('d[s]', 'd[s] is 2', r'd is {"a\0b": 3}'):
    lines.extend(['try:', '    ' + instruction, '    throw of "unexpected success"',
                  'catch err:', '    assert of [err.kind == "value", "dict key"]'])
lines.append('assert of [d["a"] == 1, "unchanged dict"]')

with tempfile.TemporaryDirectory() as td:
    d = Path(td)
    program = d/'bytes.eigs'
    tape = d/'bytes.tape'
    env = {k:v for k,v in os.environ.items() if not k.startswith('EIGS_')}
    program.write_text('\n'.join(lines) + '\n')
    subprocess.run([binary, '--lint', '--json', program], env=env, check=True, stdout=subprocess.PIPE)
    for mode in ('0', '1'):
        result = subprocess.run([binary, program], env={**env, 'EIGS_STRICT':mode}, cwd=d, capture_output=True, timeout=30)
        assert result.returncode == 0 and not result.stderr, result.stderr
    lines = lines[:3] + [r'assert of [(read_line of null) == "a\0b\n", "stdin"]']
    data = b'a\0b'
    expected = b''
    for i, raw in enumerate((b'\0ab', data, b'ab\0', bytes(range(256)))):
        path = d/f'input{i}'
        path.write_bytes(raw)
        lines.extend([f'x is read_text of "{path}"',
                      f'assert of [x == (str_from_bytes of (read_bytes of "{path}")), "reader {i}"]',
                      f'write_text of ["{d}/output{i}", x]', 'print of x'])
        expected += raw + b'\n'
    lines.extend(['print of f"a{z}b"', 'print of s[:]', 'eprint of s', 'write of s', 'flush of null'])
    expected += data + b'\n' + data + b'\n' + data
    program.write_text('\n'.join(lines) + '\n')
    env = {k:v for k,v in os.environ.items() if not k.startswith('EIGS_')}
    subprocess.run([binary, '--lint', '--json', program], env=env, check=True, stdout=subprocess.PIPE)
    for key in ('EIGS_TRACE', 'EIGS_REPLAY'):
        result = subprocess.run([binary, program], env={**env, key:str(tape)}, input=data + b"\n" if key == "EIGS_TRACE" else b"", cwd=d, capture_output=True, timeout=30)
        assert result.returncode == 0, result.stderr
        assert result.stdout == expected and result.stderr == data + b'\n', result
        if key == 'EIGS_TRACE':
            for i in range(4):
                source = d/f'input{i}'
                assert (d/f'output{i}').read_bytes() == source.read_bytes()
                source.unlink()
            for kind in (b'A ', b'N '):
                assert any(line.startswith(kind) and rb'a\x00b' in line for line in tape.read_bytes().splitlines()), kind
print('BYTE STRINGS OK', len(cases), 'builtin groups')
