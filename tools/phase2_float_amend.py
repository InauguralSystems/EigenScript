#!/usr/bin/env python3
"""R1.7-D6: derive the frozen re-render population from four live gate runs.

Kinds come from source-bound witnesses, never from legacy text ("3" can be a
float). Numeric position means line and ordinal plus identical separating
bytes; character offsets may move when a rendering grows. The anchor is the
last pre-N6 commit, including earlier accepted frozen-bar amendments.
Later NEW builtins are admitted only by a separate exact-path overlay with
accepted-anchor absence and current source/branch hashes. They never enter
the historic N6 re-render population or its kind/value comparison.
"""
import argparse
import hashlib
import io
import json
import math
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile
import os

BASE = 'b6f9db3879be5578de787ad6cf0d235b809f0e7c'
BAR = 'tests/phase2/builtins/builtins/'
PROFILES = ('release', 'server', 'server-db', 'zlib')
NUMBER = re.compile(rb'(?<![A-Za-z_0-9.])[+-]?(?:[0-9]+(?:\.[0-9]+)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?(?![A-Za-z_0-9.])')
MARKER = b'R17-D2-KINDS-BEGIN\n'
RETIREMENT_ANCHOR = 'ed09f908603a414f77ead78e241fa10aff7f2f38'
RETIREMENTS = {BAR + name + '.branch' for name in ('proc_read_buf', 'proc_read_buf.hi')}
SLICE_ANCHOR = 'db6df9e53113417cc441dc598666bca100368f6b'
SLICE_RETIREMENTS = {BAR + name + '.branch' for name in ('substr', 'list_slice')}
SYNC11_RETIREMENT_ANCHOR = '5b3b64db40cdd50c42c8ad3e9c913bb5d36a9e1a'
SYNC11_RETIREMENTS = {BAR + name + '.branch' for name in (
    'build_corpus', 'eigen_eval_loss', 'eigen_generate', 'eigen_model_load',
    'model_load_weights', 'native_train_step_builtin')}
NEAREST_PATH = BAR + 'nearest_in_range_all.branch'
NEAREST_DECISION = 'https://github.com/InauguralSystems/EigenScript/issues/1888#issuecomment-6402855103'
SIGN_EXTEND_PATH = BAR + 'sign_extend.branch'
SIGN_EXTEND_ANCHOR = 'f685b61313eec4723fa96783b280841b92715ff3'
SIGN_EXTEND_DECISION = 'https://github.com/InauguralSystems/EigenScript/issues/1896#issuecomment-7174712863'
FROUND_PATH = BAR + 'fround.branch'
R22_ANCHOR = '3a1c5e84dfb3f705f6c9033fe59606f2689a8011'
FROUND_DECISION = 'docs/design/phase2-numbers.md: fround result guard until R2.2; Round 2 item 2'
R24_ADDITION_ANCHOR = 'f09632d01e982d74cbe009db7f292c28afa8aa7e'
R24_ADDITIONS = {BAR + name + '.branch' for name in (
    'f64_bits', 'f64_from_bits', 'buf_get_bits', 'buf_set_bits')}
HTTP2351_ANCHOR = '2094be14ee131fdef517ee258c38d77c48671594'
HTTP2351_ADDITIONS = {BAR + 'http_respond.branch'}
HTTP2375_ANCHOR = '3450dff5c3bd5e9222ef6e0b05cef738cd0182e3'
HTTP2375_ADDITIONS = {BAR + 'http_fetch.branch'}
MATH2652_ANCHOR = 'c372215fd444bcdaaf36aa7730771c43770d9b97'
MATH2652_ADDITIONS = {BAR + name + '.branch' for name in ('log1p', 'expm1')}
MATH2624_ANCHOR = '6d35cb25f5b72cbec65e24c08a3ee01e805e0b9b'
MATH2624_ADDITIONS = {BAR + name + '.branch' for name in ('log2', 'log10')}
RAW1636_ANCHOR = '81a9e3ade15a802f56b2354a09986167c4c6964d'
RAW1636_ADDITIONS = {BAR + 'ewrite.branch'}
OUT1636_ANCHOR = '83c3fb3ddde2c692f238102841cc27473e0a51cd'
OUT1636_ADDITIONS = {BAR + 'eprint.branch'}
GFX2695_ANCHOR = '9b730cffc63279d7dd24b3c3a1fe21b3d4f492d4'
GFX2695_ADDITIONS = {BAR + 'gfx_text_ink.branch'}
GFX2726_ANCHOR = 'a82811da268461464133773d0877592633feca90'
GFX2726_ADDITIONS = {BAR + 'gfx_image_' + op + '.branch' for op in ('capture', 'draw', 'load', 'size')}
GFX2729_2730_ANCHOR = '3d8e972ed557aa1feab8c102766ba28a5a50cd25'
GFX2729_2730_ADDITIONS = {BAR + name + '.branch' for name in ('gfx_polygon', 'gfx_font_open')}
INT2484_ANCHOR = '8e4c76dc559c70f031dbea3fe41ccb806a49bdd3'
INT2484_ADDITIONS = {BAR + 'to_int.branch'}
IDENTITY2731_ANCHOR = 'f32c72ef23a6641e1e6ec0ea1b1bc7e53ec204b3'
IDENTITY2731_ADDITIONS = {BAR + 'same_object.branch'}
BYTES2742_ANCHOR = 'ba08a8f9f6b3debd0c691d98bc4d3eb0abbc0ab5'
BYTES2742_ADDITIONS = {BAR + 'byte_buffer.branch'}
BITS2734_ANCHOR = '6d35cb25f5b72cbec65e24c08a3ee01e805e0b9b'
BITS2734_ADDITIONS = {BAR + name + '.branch' for name in ('popcount', 'ctz', 'clz')}


def require(ok, message):
    if not ok:
        raise ValueError(message)


def git(root, *args):
    result = subprocess.run(['git', '-C', str(root), *args], capture_output=True)
    require(result.returncode == 0, 'anchor unavailable: ' + result.stderr.decode(errors='replace'))
    return result.stdout


def anchor_files(root, paths):
    result = subprocess.run(['git', '-C', str(root), 'cat-file', '--batch'],
                            input=''.join(BASE + ':' + p + '\n' for p in paths).encode(), capture_output=True)
    require(result.returncode == 0, 'cannot read anchor files')
    stream, answer = io.BytesIO(result.stdout), {}
    for path in paths:
        header = stream.readline().split()
        require(len(header) == 3 and header[1] == b'blob', 'anchor file unavailable: ' + path)
        answer[path] = stream.read(int(header[2]))
        require(stream.read(1) == b'\n', 'malformed git object stream')
    require(not stream.read(), 'unexpected git object stream tail')
    return answer


def sha(data):
    return hashlib.sha256(data).hexdigest()


def amendments_for(root, paths):
    section = (root / 'tests/phase2/builtins_changes.md').read_text().split('## Frozen .branch amendments\n', 1)
    require(len(section) == 2, 'missing frozen .branch amendment section')
    amendments = {}
    for line in section[1].split('\n## ', 1)[0].splitlines():
        if not line.startswith('|'):
            continue
        fields = [v.strip().strip('`') for v in line.strip('|').split('|')]
        if fields[0] in paths:
            require(len(fields) == 4 and fields[0] not in amendments, 'malformed/duplicate frozen amendment')
            amendments[fields[0]] = fields[1:]
    return amendments


def retired_paths(root, data):
    """Each retired probe must match its last accepted source and transcript."""
    retired = data.get('retirements', {})
    require(set(retired) == RETIREMENTS | SYNC11_RETIREMENTS | SLICE_RETIREMENTS,
            'retirement population must be exactly the approved model, process and slice paths')
    amendments = amendments_for(root, retired)
    for path, entry in retired.items():
        if path in RETIREMENTS:
            ruling, anchor = 'S10-D2', RETIREMENT_ANCHOR
        elif path in SLICE_RETIREMENTS:
            ruling, anchor = '#1833-D', SLICE_ANCHOR
        else:
            ruling, anchor = 'SYNC11-model-retirement', SYNC11_RETIREMENT_ANCHOR
        require(entry.get('ruling') == ruling and entry.get('anchor') == anchor,
                path + ': retirement needs ' + ruling + ' and its immutable accepted bank anchor')
        source = path.removesuffix('.branch') + '.eigs'
        for frozen_path, key in ((path, 'branch_sha256'), (source, 'source_sha256')):
            prior = git(root, 'show', anchor + ':' + frozen_path)
            require(sha(prior) == entry.get(key), frozen_path + ': retirement prior SHA-256 differs from bank anchor')
            removed = root / frozen_path
            require(not removed.exists() and not removed.is_symlink(), frozen_path + ': retired file still exists')
        waiver = amendments.get(path, [])
        require(len(waiver) == 3 and waiver[:2] == ['DELETED', ruling] and bool(waiver[2]),
                path + ': retirement requires an explicit DELETED ' + ruling + ' amendment')
    return set(retired)


def added_paths(root, data):
    """Admit only the named NEW builtin groups at their own accepted starts."""
    additions = data.get('additions', {})
    require(isinstance(additions, dict) and set(additions) == R24_ADDITIONS | HTTP2351_ADDITIONS | HTTP2375_ADDITIONS | MATH2652_ADDITIONS | MATH2624_ADDITIONS | RAW1636_ADDITIONS | OUT1636_ADDITIONS | GFX2695_ADDITIONS | INT2484_ADDITIONS | BITS2734_ADDITIONS | GFX2729_2730_ADDITIONS | BYTES2742_ADDITIONS | GFX2726_ADDITIONS | IDENTITY2731_ADDITIONS,
            'addition population must be exactly four R2.4-N12, one HTTP2351, one HTTP2375, two MATH2652, two MATH2624, one RAW1636, one OUT1636, one GFX2695, one INT2484, three BITS2734 two GFX2729-2730 one BYTES2742 four GFX2726 paths and one IDENTITY2731 path')
    amendments = amendments_for(root, additions)
    for paths, ruling, anchor in ((R24_ADDITIONS, 'R2.4-N12', R24_ADDITION_ANCHOR),
                                  (HTTP2351_ADDITIONS, 'HTTP2351', HTTP2351_ANCHOR),
                                  (HTTP2375_ADDITIONS, 'HTTP2375', HTTP2375_ANCHOR),
                                  (MATH2652_ADDITIONS, 'MATH2652', MATH2652_ANCHOR),
                                  (MATH2624_ADDITIONS, 'MATH2624', MATH2624_ANCHOR),
                                  (OUT1636_ADDITIONS, 'OUT1636', OUT1636_ANCHOR),
                                  (RAW1636_ADDITIONS, 'RAW1636', RAW1636_ANCHOR),
                                  (GFX2695_ADDITIONS, 'GFX2695', GFX2695_ANCHOR),
                                  (INT2484_ADDITIONS, 'INT2484', INT2484_ANCHOR),
                                  (IDENTITY2731_ADDITIONS, 'IDENTITY2731', IDENTITY2731_ANCHOR),
                                  (BYTES2742_ADDITIONS, 'BYTES2742', BYTES2742_ANCHOR),
                                  (BITS2734_ADDITIONS, 'BITS2734', BITS2734_ANCHOR),
                                  (GFX2729_2730_ADDITIONS, 'GFX2729-2730', GFX2729_2730_ANCHOR),
                                  (GFX2726_ADDITIONS, 'GFX2726', GFX2726_ANCHOR)):
        prior = set(git(root, 'ls-tree', '-r', '--name-only', anchor,
                        '--', BAR).decode().splitlines())
        for path in sorted(paths):
            entry = additions[path]
            require(isinstance(entry, dict) and entry.get('ruling') == ruling and
                    entry.get('anchor') == anchor,
                    path + ': addition needs ' + ruling + ' and its accepted start anchor')
            source = path.removesuffix('.branch') + '.eigs'
            for current_path, key in ((path, 'branch_sha256'), (source, 'source_sha256')):
                require(current_path not in prior,
                        current_path + ': addition already existed at the accepted start')
                require(sha((root / current_path).read_bytes()) == entry.get(key),
                        current_path + ': addition SHA-256 differs from reviewed bytes')
            waiver = amendments.get(path, [])
            require(len(waiver) == 3 and waiver[:2] == [entry['branch_sha256'], ruling] and bool(waiver[2]),
                    path + ': addition requires an exact SHA-256 ' + ruling + ' amendment and reason')
    return set(additions)


def apply_semantic_amendment(root, data, frozen):
    """#1888 changes only the old self-neighbor index; this is not N6 text."""
    entries = data.get('semantic_amendments', {})
    require(set(entries) == {NEAREST_PATH, FROUND_PATH},
            'semantic amendment population must be exactly nearest_in_range_all and R2.2 fround')
    entry = entries[NEAREST_PATH]
    require(entry.get('ruling') == 'S10-D2' and entry.get('anchor') == RETIREMENT_ANCHOR and
            entry.get('decision') == NEAREST_DECISION, NEAREST_PATH + ': semantic amendment lacks its recorded decision/anchor')
    before = b'[1, "int", "float", "float"]\nrc=0\n'
    after = b'[0, "int", "float", "float"]\nrc=0\n'
    source = NEAREST_PATH.removesuffix('.branch') + '.eigs'
    prior = git(root, 'show', RETIREMENT_ANCHOR + ':' + NEAREST_PATH)
    source_bytes = git(root, 'show', RETIREMENT_ANCHOR + ':' + source)
    require(prior == before == frozen[NEAREST_PATH] and sha(prior) == entry.get('old_sha256') and
            sha(after) == entry.get('new_sha256'), NEAREST_PATH + ': semantic amendment is not exactly the approved index 1 to 0 change')
    require(sha(source_bytes) == entry.get('source_sha256') and (root / source).read_bytes() == source_bytes,
            source + ': semantic amendment changed the frozen source/type witness')
    waiver = amendments_for(root, entries).get(NEAREST_PATH, [])
    require(len(waiver) == 3 and waiver[:2] == [sha(after), 'S10-D2'] and bool(waiver[2]),
            NEAREST_PATH + ': semantic amendment requires its exact SHA-256 S10-D2 amendment')
    require((root / NEAREST_PATH).read_bytes() == after, NEAREST_PATH + ': semantic amendment differs from approved bytes')
    frozen[NEAREST_PATH] = after


def apply_sign_extend_amendment(root, data, frozen):
    """#1896 permits exactly its two-line sign_extend change, selected by the ledger."""
    entry = data.get('sign_extend_amendment', {})
    require(entry.get('anchor') == SIGN_EXTEND_ANCHOR and
            entry.get('decision') == SIGN_EXTEND_DECISION,
            SIGN_EXTEND_PATH + ': missing #1896 decision/anchor')
    source = SIGN_EXTEND_PATH.removesuffix('.branch') + '.eigs'
    before = git(root, 'show', SIGN_EXTEND_ANCHOR + ':' + SIGN_EXTEND_PATH)
    source_bytes = git(root, 'show', SIGN_EXTEND_ANCHOR + ':' + source)
    first = b'[9007199254740865, "int"]'
    second = b'["overflow", "value"]'
    require(before.count(first) == 1 and before.count(second) == 1,
            SIGN_EXTEND_PATH + ': base does not contain the two decision sites exactly once')
    after = before.replace(first, b'[-127, "int"]').replace(second, b'["overflow-answer", -1]')
    require(sha(before) == entry.get('base_sha256') and sha(after) == entry.get('new_sha256'),
            SIGN_EXTEND_PATH + ': #1896 recorded hashes do not match the exact two replacements')
    require(sha(source_bytes) == entry.get('source_sha256') and
            (root / source).read_bytes() == source_bytes,
            source + ': #1896 changed the frozen scenario')
    section = (root / 'tests/phase2/builtins_changes.md').read_text().split('## Frozen .branch amendments\n', 1)
    require(len(section) == 2, 'missing frozen .branch amendment section')
    decision_rows = []
    for line in section[1].split('\n## ', 1)[0].splitlines():
        if not line.startswith('|'):
            continue
        fields = [value.strip().strip('`') for value in line.strip('|').split('|')]
        if len(fields) == 4 and fields[2] == '#1896':
            decision_rows.append(fields)
    waiver = amendments_for(root, [SIGN_EXTEND_PATH]).get(SIGN_EXTEND_PATH, [])
    current = (root / SIGN_EXTEND_PATH).read_bytes()
    if waiver[:2] == [entry['base_sha256'], 'R1.6b-D1']:
        require(len(waiver) == 3 and bool(waiver[2]) and not decision_rows,
                SIGN_EXTEND_PATH + ': base state must have only its R1.6b-D1 ledger row')
        require(current == before, SIGN_EXTEND_PATH + ': R1.6b-D1 requires the BASE bytes')
        frozen[SIGN_EXTEND_PATH] = before
    elif waiver[:2] == [entry['new_sha256'], '#1896']:
        require(len(waiver) == 3 and bool(waiver[2]) and
                decision_rows == [[SIGN_EXTEND_PATH, entry['new_sha256'], '#1896', waiver[2]]],
                SIGN_EXTEND_PATH + ': #1896 must name only sign_extend and its exact decided SHA-256')
        require(current == after, SIGN_EXTEND_PATH + ': #1896 requires exactly the two decided replacements')
        frozen[SIGN_EXTEND_PATH] = after
    else:
        raise ValueError(SIGN_EXTEND_PATH + ': ledger must select BASE/R1.6b-D1 or the exact #1896 bytes')



def apply_fround_semantic_amendment(root, data, frozen):
    """R2.2-N11's two explicitly scheduled values; no file is waived."""
    entry = data['semantic_amendments'][FROUND_PATH]
    require(entry.get('ruling') == 'R2.2-N11' and
            entry.get('anchor') == R22_ANCHOR and entry.get('decision') == FROUND_DECISION,
            FROUND_PATH + ': missing R2.2 fround authority')
    before = git(root, 'show', R22_ANCHOR + ':' + FROUND_PATH)
    positive, negative = b'[1e+308, "float"]\n', b'[-1e+308, "float"]\n'
    require(before.count(positive) == 1 and before.count(negative) == 1,
            FROUND_PATH + ': R2.1 transcript no longer has exactly two clamps')
    after = before.replace(positive, b'[inf, "float"]\n').replace(negative, b'[-inf, "float"]\n')
    require(sha(before) == entry.get('old_sha256') and sha(after) == entry.get('new_sha256') and
            (root / FROUND_PATH).read_bytes() == after,
            FROUND_PATH + ': not exactly the approved two-value IEEE amendment')
    source = FROUND_PATH.removesuffix('.branch') + '.eigs'
    original = git(root, 'show', R22_ANCHOR + ':' + source)
    require(sha(original) == entry.get('source_sha256') and (root / source).read_bytes() == original,
            source + ': frozen fround scenario changed')
    waiver = amendments_for(root, [FROUND_PATH]).get(FROUND_PATH, [])
    require(len(waiver) == 3 and waiver[:2] == [sha(after), 'R2.2-N11'] and bool(waiver[2]),
            FROUND_PATH + ': exact SHA-256 R2.2-N11 amendment required')
    prior = frozen[FROUND_PATH]
    require(sha(prior) == entry.get('pre_n6_sha256') and
            prior.count(positive) == 1 and prior.count(negative) == 1,
            FROUND_PATH + ': pre-N6 provenance changed')
    frozen[FROUND_PATH] = prior.replace(positive, b'[inf, "float"]\n').replace(negative, b'[-inf, "float"]\n')


def apply_diagnostic_amendment(root, frozen):
    """S10-D3 overlays one exact main diagnostic; float rules stay unchanged."""
    path = BAR + 'read_text.branch'
    source = path.removesuffix('.branch') + '.eigs'
    before = git(root, 'show', RETIREMENT_ANCHOR + ':' + path)
    old_line = b'["over-cap-tail", " is 10485761 bytes, over the 10485760-byte cap"]\n'
    new_line = '["over-cap-tail", " is 10485761 bytes, over the 10485760-byte cap — pass read_text of [path, max_bytes] (hard ceiling 536870912) to raise it"]\n'.encode()
    require(before.count(old_line) == 1, path + ': bank diagnostic anchor changed')
    after = before.replace(old_line, new_line)
    require(frozen[path] == before, path + ': pre-N6 diagnostic differs from bank')
    require((root/path).read_bytes() == after, path + ': not exactly the S10-D3 diagnostic amendment')
    # The checked suffix must preserve the entire diagnostic after the path.
    original = git(root, 'show', RETIREMENT_ANCHOR + ':' + source)
    prefix = b'substr of [e.message, len of prefix_text, 1000]'
    require(original.count(prefix) == 1, source + ': diagnostic extraction anchor changed')
    require((root/source).read_bytes() == original.replace(prefix, b'e.message[len of prefix_text:]'),
            source + ': S10-D3 changed the frozen scenario')
    waiver = amendments_for(root, [path]).get(path, [])
    require(len(waiver) == 3 and waiver[:2] == [sha(after), 'S10-D3'] and bool(waiver[2]),
            path + ': exact SHA-256 S10-D3 amendment required')
    frozen[path] = after


def apply_task_handle_amendment(root, frozen):
    # The numeric probes now lose task provenance. Keep the successful
    # join on the original handle and pin both refusals independently.
    path = BAR + 'task_join.branch'
    require(frozen[path] == b'["id-fraction", "value"]\n[42, "int"]\nrc=0\n',
            path + ': unexpected task baseline')
    frozen[path] = (b'["id-fraction", "type_mismatch"]\n["id-integral", "type_mismatch"]\n'
                    b'[42, "int"]\nrc=0\n')
    require(amendments_for(root, [path]).get(path, [])[:2] == [sha(frozen[path]), '#3097'],
            path + ': tagged task amendment required')

    for name in ("task_alive", "task_detach", "task_kill", "task_send"):
        path = BAR + name + ".branch"
        before = b'["id-fraction", "value"]\n'
        require(frozen[path].startswith(before), path + ": unexpected task baseline")
        frozen[path] = (b'["id-fraction", "type_mismatch"]\n["id-integral", "type_mismatch"]\n'
                        + frozen[path][len(before):])
        require(amendments_for(root, [path]).get(path, [])[:2] == [sha(frozen[path]), "#3113"],
                path + ": tagged task amendment required")


def derive(root, observations, output):
    """Compare every gate transcript, against current bytes and the D2 anchor.

    Current differences are new D6 candidates. Anchor differences also include
    the D2 amendments already accepted before this continuation.
    """
    directories = {}
    for arg in observations:
        profile, directory = arg.split('=', 1)
        require(profile in PROFILES and profile not in directories, 'invalid/duplicate profile: ' + profile)
        directories[profile] = Path(directory)
    require(set(directories) == set(PROFILES), 'derive needs all four gate profiles')
    paths = git(root, 'ls-tree', '-r', '--name-only', BASE, '--', BAR).decode().splitlines()
    metadata = json.loads((root / 'tests/phase2/r17_float_text.json').read_text())
    retired = retired_paths(root, metadata)
    paths = [p for p in paths if p.endswith('.branch') and p not in retired]
    frozen = anchor_files(root, paths)
    apply_semantic_amendment(root, metadata, frozen)
    apply_sign_extend_amendment(root, metadata, frozen)
    apply_diagnostic_amendment(root, frozen)
    apply_task_handle_amendment(root, frozen)
    files, current_differences, runs = {}, {}, {}
    for profile in PROFILES:
        directory = directories[profile]
        require({p.name for p in directory.glob('*.branch')} == {Path(p).name for p in paths},
                profile + ': gate transcript population differs from frozen population')
        hashes = {}
        for path in paths:
            live = (directory / Path(path).name).read_bytes()
            require(live.endswith(b'rc=0\n') or live == (root/path).read_bytes(), path + ': failed live probe')
            hashes[path] = sha(live)
            if live != (root / path).read_bytes():
                current_differences.setdefault(path, []).append(profile)
            if live != frozen[path]:
                entry = files.setdefault(path, dict(old_sha256=sha(frozen[path]),
                    current_sha256=sha((root/path).read_bytes()), profiles=[]))
                entry['profiles'].append(profile)
                if 'live_sha256' in entry:
                    require(entry['live_sha256'] == sha(live), path + ': output differs across profiles')
                entry['live_sha256'] = sha(live)
        runs[profile] = dict(directory=str(directory), examined=len(paths), transcripts=hashes)
    require(bool(files), 'derived amendment population is empty')
    result = dict(schema=1, ruling='R1.7-D6', base=BASE, profiles=list(PROFILES),
        current_differences=current_differences, files=files, runs=runs)
    output.write_text(json.dumps(result, indent=2, sort_keys=True) + '\n')
    print('float-amend: derived profiles=%d examined=%d new=%d cumulative=%d' %
          (len(runs), len(paths), len(current_differences), len(files)))
    return result


def split(line):
    matches = list(NUMBER.finditer(line))
    parts, end = [], 0
    for match in matches:
        parts.append(line[end:match.start()])
        end = match.end()
    return parts + [line[end:]], [m.group() for m in matches]


def double(token):
    value = float(token)
    require(math.isfinite(value), 'non-finite float token')
    return struct.pack('>d', value)


def render(old, kinds, path):
    lines = old.splitlines(keepends=True)
    require(len(lines) == len(kinds), path + ': line count differs from kind metadata')
    result = []
    for number, (line, line_kinds) in enumerate(zip(lines, kinds), 1):
        parts, tokens = split(line)
        require(len(tokens) == len(line_kinds), '%s:%d: numeric population differs from kind metadata' % (path, number))
        out = parts[0]
        for token, kind, suffix in zip(tokens, line_kinds, parts[1:]):
            require(kind in ('int', 'float', 'text'), path + ': unknown numeric kind ' + str(kind))
            if kind == 'text':
                replacement = token
            elif kind == 'int':
                require(re.fullmatch(rb'-?(?:0|[1-9][0-9]*)', token) is not None, path + ': non-integral int token')
                replacement = token
            else:
                double(token)
                replacement = repr(float(token)).encode('ascii')
            out += replacement + suffix
        result.append(out)
    return b''.join(result)


def check_pair(old, new, kinds, path):
    expected = render(old, kinds, path)
    a, b = old.splitlines(keepends=True), new.splitlines(keepends=True)
    require(len(a) == len(b), path + ': line count changed')
    floats = 0
    for number, (left, right, line_kinds) in enumerate(zip(a, b, kinds), 1):
        lp, lt = split(left)
        rp, rt = split(right)
        label = '%s:%d' % (path, number)
        require(len(lt) == len(rt), label + ': numeric token count changed')
        require(lp == rp, label + ': non-float text or numeric position changed')
        for ordinal, (x, y, kind) in enumerate(zip(lt, rt, line_kinds), 1):
            where = label + ' token ' + str(ordinal)
            if kind in ('int', 'text'):
                require(x == y, where + ': integer spelling/value/kind changed')
            else:
                require(double(x) == double(y), where + ': double bits changed')
                require(y.decode('ascii') == repr(float(y)), where + ': float kind/text is not Python repr')
                floats += 1
    require(new == expected, path + ': amendment is not the complete N6 re-render')
    return floats


def load(root, metadata):
    data = json.loads(metadata.read_text())
    require(data.get('schema') == 2 and data.get('ruling') == 'R1.7-D6' and data.get('base') == BASE,
            'unsupported metadata schema/ruling/anchor')
    files = data.get('files', {})
    population = data.get('population', {})
    require(bool(files) and set(files) == set(population), 'metadata file population differs from the derived gate population')
    require(set(data.get('profiles', [])) == set(PROFILES), 'population must cover all four profiles')
    retired = retired_paths(root, data)
    require(not (retired & (set(files) | set(population))), 'retired path remains in the active re-render population')
    for path, profiles in population.items():
        require(path.startswith(BAR) and path.endswith('.branch') and '/' not in path[len(BAR):], 'invalid population path: ' + path)
        require(bool(profiles) and set(profiles) <= set(PROFILES), path + ': invalid profile population')
    paths = git(root, 'ls-tree', '-r', '--name-only', BASE, '--', BAR).decode().splitlines()
    require(retired <= set(paths), 'retirement path was not in the frozen pre-N6 population')
    additions = added_paths(root, data)
    require(not (additions & (set(paths) | set(population) | set(files))),
            'addition path overlaps the historic frozen or derived re-render population')
    branch_paths = [path for path in paths if path.endswith('.branch') and path not in retired]
    source_paths = [path.removesuffix('.branch') + '.eigs' for path in files]
    anchored = anchor_files(root, branch_paths + source_paths)
    frozen = {path: anchored[path] for path in branch_paths}
    require(bool(frozen), 'anchor has no frozen files')
    apply_semantic_amendment(root, data, frozen)
    apply_sign_extend_amendment(root, data, frozen)
    apply_fround_semantic_amendment(root, data, frozen)
    apply_diagnostic_amendment(root, frozen)
    apply_task_handle_amendment(root, frozen)
    for path, entry in files.items():
        old = frozen.get(path)
        require(old is not None and sha(old) == entry['old_sha256'], path + ': old bytes do not match pinned pre-N6 hash')
        source = path.removesuffix('.branch') + '.eigs'
        baseline = anchored[source]
        require(sha(baseline) == entry['source_sha256'] and (root / source).read_bytes() == baseline,
                source + ': probe source changed; kind provenance must be reviewed')
        source_lines = baseline.decode().splitlines()
        old_lines = old.splitlines(keepends=True)
        require(old_lines[-1] == b'rc=0\n', path + ': missing fixed rc=0 trailer')
        line_kinds = [[None] * len(split(line)[1]) for line in old_lines]
        line_kinds[-1] = ['int']
        require(bool(entry['witnesses']), path + ': no kind witnesses')
        for witness in entry['witnesses']:
            require(witness['expression'] in source_lines[witness['line'] - 1], source + ': kind witness no longer comes from its source line')
            require(witness['kind'] in ('int', 'float', 'text'), source + ': invalid kind witness')
            require(witness.get('reader', 'num_type') == ('type' if witness['kind'] == 'text' else 'num_type'), source + ': invalid kind reader')
            require(witness.get('transform') in (None, 'num'), source + ': invalid witness transform')
            require(all(type(i) is int and i >= 0 for i in witness.get('index_path', [])), source + ': invalid witness index path')
            require(bool(witness['positions']), source + ': kind witness explains no tokens')
            for line, ordinal in witness['positions']:
                require(1 <= line < len(old_lines) and 1 <= ordinal <= len(line_kinds[line - 1]),
                        path + ': kind witness position outside numeric population')
                require(line_kinds[line - 1][ordinal - 1] is None, path + ': duplicate numeric kind witness')
                line_kinds[line - 1][ordinal - 1] = witness['kind']
        require(all(kind is not None for row in line_kinds for kind in row), path + ': numeric token has no kind witness')
        entry['line_kinds'] = line_kinds
        render(old, entry['line_kinds'], path)
    return data, frozen


def run_witnesses(root, binary, data, expected):
    env = {key: value for key, value in os.environ.items()
           if not key.startswith('EIGS_') and key not in ('LD_PRELOAD', 'LD_AUDIT')}
    for path, entry in data['files'].items():
        source = (root / (path.removesuffix('.branch') + '.eigs')).read_bytes()
        def expression(w):
            e = '(' + w['expression'] + ')'
            e += ''.join('[' + str(i) + ']' for i in w.get('index_path', []))
            return '(num of ' + e + ')' if w.get('transform') == 'num' else e
        tail = '\nprint of "R17-D2-KINDS-BEGIN"\n' + ''.join(
            'print of (' + w.get('reader', 'num_type') + ' of ' + expression(w) + ')\n' for w in entry['witnesses'])
        with tempfile.TemporaryDirectory(prefix='r17-d2-kind-') as temp:
            probe = Path(temp) / 'witness.eigs'
            probe.write_bytes(source + tail.encode())
            case = Path(path).stem
            rows = [line.split('\t') for line in (root / 'tests/phase2/builtins/cases.tsv').read_text().splitlines()[1:]]
            row = next(r for r in rows if r[0] == case)
            require(row[2] == '-', path + ': kind witness needs an observation hook')
            stdin = b'' if row[3] == '-' else (root / BAR / '_stdin' / row[3]).read_bytes()
            result = subprocess.run([str(binary), str(probe)], cwd=temp, env={**env, 'EIGS_PROBE_TMP':temp},
                                    input=stdin, capture_output=True, timeout=10)
        require(result.returncode == 0 and not result.stderr,
                path + ': kind witness failed rc=%d stderr=%r' % (result.returncode, result.stderr))
        require(result.stdout.count(MARKER) == 1, path + ': kind witness marker missing/duplicated')
        actual, kinds = result.stdout.split(MARKER)
        require(actual + b'rc=0\n' == expected[path], path + ': runtime probe differs from the checked frozen text')
        wanted = ''.join(('str' if w['kind'] == 'text' else w['kind']) + '\n' for w in entry['witnesses']).encode()
        require(kinds == wanted, path + ': runtime kind witness changed: ' + repr(kinds))
    print('float-amend: runtime kind witnesses binary=%s files=%d PASS' % (binary, len(data['files'])))


def check(root, metadata, candidate_dir=None, baseline_binary=None, binary=None):
    data, frozen = load(root, metadata)
    if candidate_dir:
        paths = list(candidate_dir.rglob('*'))
        present = {p.relative_to(candidate_dir).as_posix() for p in paths}
        expected = {Path(p).name for p in data['files']}
        require(not expected - present,
                'candidate file population is missing: ' + ', '.join(sorted(expected - present)))
        require(not present - expected,
                'candidate file population has extra: ' + ', '.join(sorted(present - expected)))
        actual = {path: (candidate_dir / Path(path).name).read_bytes() for path in data['files']}
    else:
        actual = {p.relative_to(root).as_posix(): p.read_bytes() for p in (root / BAR).rglob('*.branch')}
        require(set(actual) == set(frozen) | set(data['additions']), 'frozen .branch file population changed')
        require(all(actual[p] == frozen[p] for p in frozen if p not in data['files']),
                'a frozen file outside the derived population changed')
    changed, tokens = [], 0
    for path, entry in data['files'].items():
        tokens += check_pair(frozen[path], actual[path], entry['line_kinds'], path)
        if actual[path] != frozen[path]:
            changed.append(path)
            print('float-amend: R1.7-D6 path=%s SHA-256=%s' % (path, sha(actual[path])))
    require(len(changed) == len(data['files']), 'derived population contains an unchanged row')
    if baseline_binary:
        baseline_expected = dict(frozen)
        baseline_expected[FROUND_PATH] = git(root, 'show', BASE + ':' + FROUND_PATH)
        run_witnesses(root, baseline_binary, data, baseline_expected)
    if binary:
        run_witnesses(root, binary, data, actual)
    print('float-amend: examined=%d amended=%d floats=%d PASS' % (len(data['files']), len(changed), tokens))
    return data, actual, changed


def self_test(root, metadata):
    data, frozen = load(root, metadata)
    with tempfile.TemporaryDirectory(prefix='r17-d2-selftest-') as temp:
        directory = Path(temp)
        good = {Path(p).name: render(frozen[p], e['line_kinds'], p) for p, e in data['files'].items()}
        class CheckResult:
            def __init__(self, returncode, stderr=b''):
                self.returncode, self.stderr = returncode, stderr
        def invoke():
            try:
                # Plants need only the verdict; avoid formatting the complete
                # 67-path success report for every in-process mutation.
                saved_stdout = sys.stdout
                sys.stdout = io.StringIO()
                try:
                    check(root, metadata, directory)
                finally:
                    sys.stdout = saved_stdout
                return CheckResult(0)
            except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
                return CheckResult(1, str(error).encode())
        def write(files):
            for p in directory.glob('*'):
                p.unlink()
            for name, body in files.items():
                (directory / name).write_bytes(body)
        write(good)
        require(invoke().returncode == 0, 'self-test positive complete Python-repr amendment failed')
        plants = {
            'value': ('fround.branch', lambda b: b.replace(b'0.10000000149011612', b'0.2'), b'fround.branch:1 token 1: double bits changed'),
            'restored-clamp': ('fround.branch', lambda b: b.replace(b'[inf,', b'[1e+308,', 1), b'fround.branch:2: numeric token count changed'),
            'kind': ('str.branch', lambda b: b.replace(b'"3.0"', b'"3"'), b'str.branch:1 token 3: float kind/text is not Python repr'),
            'integer': ('json_encode.branch', lambda b: b.replace(b'9007199254740993', b'9007199254740992', 1), b'json_encode.branch:1 token 2: integer spelling/value/kind changed'),
            'integer-kind': ('json_encode.branch', lambda b: b.replace(b'[3,', b'[3.0,', 1), b'json_encode.branch:1 token 1: integer spelling/value/kind changed'),
            'non-float-text': ('json_build.branch', lambda b: b.replace(b'"a"', b'"z"'), b'json_build.branch:1: non-float text or numeric position changed'),
            'missing-token': ('min.branch', lambda b: b.replace(b'[3, "int"]', b'["int"]', 1), b'min.branch:2: numeric token count changed'),
            'extra-token': ('max.branch', lambda b: b.replace(b'[3, "int"]', b'[3, 4, "int"]', 1), b'max.branch:2: numeric token count changed'),
            'float-render': ('str.branch', lambda b: b.replace(b'"2.5"', b'"2.50"'), b'str.branch:1 token 2: float kind/text is not Python repr'),
            'position': ('json_build.branch', lambda b: b.replace(b'"b": 2.5', b'2.5: "b"'), b'json_build.branch:1: non-float text or numeric position changed'),
        }
        count = 0
        for label, (name, mutate, message) in plants.items():
            bad = dict(good)
            bad[name] = mutate(bad[name])
            require(bad[name] != good[name], 'self-test plant did not take: ' + label)
            write(bad)
            result = invoke()
            require(result.returncode == 1 and message in result.stderr, 'self-test plant survived: ' + label)
            print('float-amend-self-test: %s rejected PASS' % label)
            count += 1
        for label, files, message in [('missing-file', {k: v for k, v in good.items() if k != 'str.branch'}, b'candidate file population is missing: str.branch'),
                                      ('extra-file', dict(good, extra_branch=b'0\n'), b'candidate file population has extra: extra.branch')]:
            if label == 'extra-file':
                files['extra.branch'] = files.pop('extra_branch')
            write(files)
            result = invoke()
            require(result.returncode == 1 and message in result.stderr, 'self-test plant survived: ' + label)
            print('float-amend-self-test: %s rejected PASS' % label)
            count += 1
        tree = directory / 'tree'
        result = subprocess.run(['git', '-C', str(root), 'worktree', 'add', '--detach', str(tree), 'HEAD'],
                                capture_output=True)
        require(result.returncode == 0, 'self-test could not create scratch worktree: ' +
                result.stderr.decode(errors='replace'))
        try:
            for relative in ('tools/phase2_float_amend.py', 'tests/phase2/r17_float_text.json'):
                (tree / relative).write_bytes((root / relative).read_bytes())
            # The metadata can name new, not-yet-committed builtin fixtures.
            # Stage their reviewed bytes as well as the candidate checker.
            for branch in data.get('additions', {}):
                for relative in (branch, branch.removesuffix('.branch') + '.eigs'):
                    (tree / relative).write_bytes((root / relative).read_bytes())
            ledger_path = Path('tests/phase2/builtins_changes.md')
            branch_path = Path(SIGN_EXTEND_PATH)
            source_path = Path(SIGN_EXTEND_PATH.removesuffix('.branch') + '.eigs')
            # Preserve every later accepted ledger row.  Only this decision's
            # source and branch come from its anchor.
            originals = {
                ledger_path: (root / ledger_path).read_bytes(),
                branch_path: git(root, 'show', SIGN_EXTEND_ANCHOR + ':' + branch_path.as_posix()),
                source_path: git(root, 'show', SIGN_EXTEND_ANCHOR + ':' + source_path.as_posix()),
            }
            def reset_state():
                for path, body in originals.items():
                    (tree / path).write_bytes(body)
                # Normalize just the sign_extend row to the base state; the
                # checkout normally contains the accepted #1896 state.
                set_row(data['sign_extend_amendment']['base_sha256'], 'R1.6b-D1', ' base state')
            def set_row(digest, ruling, reason=' planted self-test row'):
                ledger = (tree / ledger_path).read_text()
                lines = ledger.splitlines(keepends=True)
                matches = [i for i, line in enumerate(lines) if line.startswith('| `' + SIGN_EXTEND_PATH + '` |')]
                require(len(matches) == 1, 'self-test sign_extend ledger must contain exactly one row')
                ending = '\n' if lines[matches[0]].endswith('\n') else ''
                lines[matches[0]] = '| `%s` | `%s` | %s |%s |%s' % (
                    SIGN_EXTEND_PATH, digest, ruling, reason, ending)
                (tree / ledger_path).write_text(''.join(lines))
            def select_new(body):
                set_row(data['sign_extend_amendment']['new_sha256'], '#1896')
                (tree / branch_path).write_bytes(body)
            def state_check(selected_data=None, before_override=None):
                selected_data = selected_data or data
                frozen_state = {SIGN_EXTEND_PATH: before_override or originals[branch_path]}
                saved_git = globals()['git']
                if before_override is not None:
                    def planted_git(selected_root, *args):
                        if args == ('show', selected_data['sign_extend_amendment']['anchor'] + ':' + SIGN_EXTEND_PATH):
                            return before_override
                        return saved_git(selected_root, *args)
                    globals()['git'] = planted_git
                try:
                    apply_sign_extend_amendment(tree, selected_data, frozen_state)
                    return CheckResult(0)
                except (OSError, ValueError, KeyError, IndexError, TypeError) as error:
                    return CheckResult(1, str(error).encode())
                finally:
                    globals()['git'] = saved_git
            reset_state()
            require(state_check().returncode == 0, 'self-test BASE/R1.6b-D1 positive failed')
            before = originals[branch_path]
            decided = before.replace(b'[9007199254740865, "int"]', b'[-127, "int"]').replace(
                b'["overflow", "value"]', b'["overflow-answer", -1]')
            require(sha(decided) == data['sign_extend_amendment']['new_sha256'],
                    'self-test computed #1896 bytes differ from the decision hash')
            reset_state(); select_new(decided)
            require(state_check().returncode == 0, 'self-test #1896 positive failed')
            print('float-amend-self-test: sign-extend-states positive PASS')
            state_plants = []
            reset_state(); (tree / branch_path).write_bytes(decided)
            state_plants.append(('sign-extend-new-with-old-row', state_check(), b'R1.6b-D1 requires the BASE bytes'))
            # Exercise the operator's command, not just check() in this process:
            # printing FAIL with exit 0 must not satisfy the rejected plant.
            state_plants.append(('sign-extend-command-line-exit', subprocess.run(
                [sys.executable, str(tree / 'tools/phase2_float_amend.py'), '--root', str(tree)],
                capture_output=True, timeout=30), b'R1.6b-D1 requires the BASE bytes'))
            reset_state(); one_more = decided + b'\n'; select_new(one_more)
            state_plants.append(('sign-extend-extra-byte-nonmatching-ledger', state_check(), b'#1896 requires exactly the two decided replacements'))
            reset_state(); (tree / branch_path).write_bytes(one_more); set_row(sha(one_more), '#1896')
            state_plants.append(('sign-extend-extra-byte-matching-ledger', state_check(), b'ledger must select BASE/R1.6b-D1'))
            reset_state(); minus128 = decided.replace(b'[-127, "int"]', b'[-128, "int"]'); (tree / branch_path).write_bytes(minus128); set_row(sha(minus128), '#1896')
            planted_data = json.loads(json.dumps(data))
            planted_data['sign_extend_amendment']['new_sha256'] = sha(minus128)
            state_plants.append(('sign-extend-minus-128-matching-records', state_check(planted_data),
                                 b'#1896 recorded hashes do not match the exact two replacements'))
            reset_state(); (tree / source_path).write_bytes(originals[source_path] + b'\n')
            state_plants.append(('sign-extend-source-edit', state_check(), b'#1896 changed the frozen scenario'))
            reset_state(); ledger = (tree / ledger_path).read_text().replace(
                '## Frozen .branch amendments\n', '## Planted .branch amendments\n', 1)
            (tree / ledger_path).write_text(ledger)
            state_plants.append(('sign-extend-missing-ledger-section', state_check(),
                                 b'missing frozen .branch amendment section'))
            for label, body in (
                    ('sign-extend-first-replacement', before.replace(b'[9007199254740865, "int"]', b'[-127, "int"]')),
                    ('sign-extend-second-replacement', before.replace(b'["overflow", "value"]', b'["overflow-answer", -1]')),
                    ('sign-extend-crlf', decided.replace(b'\n', b'\r\n'))):
                reset_state(); (tree / branch_path).write_bytes(body); set_row(sha(body), '#1896')
                state_plants.append((label, state_check(), b'ledger must select BASE/R1.6b-D1'))
            for ruling in ('# 1896', '1896'):
                reset_state(); (tree / branch_path).write_bytes(decided); set_row(sha(decided), ruling)
                state_plants.append(('sign-extend-ruling-' + ruling.replace(' ', '-'), state_check(),
                                     b'ledger must select BASE/R1.6b-D1'))
            reset_state(); ledger = (tree / ledger_path).read_text()
            heading, section = ledger.split('## Frozen .branch amendments\n', 1)
            table, suffix = section.split('\n## ', 1)
            table += '\n| `tests/phase2/builtins/not-sign-extend.branch` | `00` | #1896 | relabelled base-state row |'
            (tree / ledger_path).write_text(heading + '## Frozen .branch amendments\n' + table + '\n## ' + suffix)
            state_plants.append(('sign-extend-base-decision-row', state_check(), b'base state must have only its R1.6b-D1 ledger row'))
            # Membership is independent of branch bytes. Relabel an existing,
            # unchanged path in the decided state, including the table parser's
            # backtick and surrounding-whitespace spellings of the same ruling.
            other_path = BAR + 'nearest_in_range_all.branch'
            other_bytes = (tree / other_path).read_bytes()
            for label, ruling in (('plain', '#1896'), ('backticks', '`#1896`'),
                                  ('whitespace', '  #1896  ')):
                reset_state(); select_new(decided)
                ledger = (tree / ledger_path).read_text()
                lines = ledger.splitlines(keepends=True)
                matches = [i for i, line in enumerate(lines) if line.startswith('| `' + other_path + '` |')]
                require(len(matches) == 1, 'self-test other ledger path must contain exactly one row')
                fields = lines[matches[0]].split('|')
                fields[3] = ' ' + ruling + ' '
                lines[matches[0]] = '|'.join(fields)
                (tree / ledger_path).write_text(''.join(lines))
                require((tree / other_path).read_bytes() == other_bytes,
                        'self-test relabel changed the other path bytes')
                state_plants.append(('sign-extend-new-other-decision-row-' + label, state_check(),
                                     b'#1896 must name only sign_extend'))
            reset_state(); set_row(data['sign_extend_amendment']['base_sha256'], 'R1.6b-D2')
            state_plants.append(('sign-extend-base-other-ruling', state_check(),
                                 b'ledger must select BASE/R1.6b-D1'))
            reset_state(); set_row(data['sign_extend_amendment']['new_sha256'], 'R1.6b-D1')
            state_plants.append(('sign-extend-new-sha-base-ruling', state_check(), b'ledger must select BASE/R1.6b-D1'))
            for key, message in (('anchor', b'missing #1896 decision/anchor'), ('decision', b'missing #1896 decision/anchor'),
                                 ('base_sha256', b'#1896 recorded hashes do not match'), ('source_sha256', b'#1896 changed the frozen scenario')):
                reset_state(); planted = json.loads(json.dumps(data)); planted['sign_extend_amendment'][key] = 'planted'
                state_plants.append(('sign-extend-metadata-' + key, state_check(planted), message))
            reset_state(); set_row(data['sign_extend_amendment']['base_sha256'], 'R1.6b-D1', '')
            state_plants.append(('sign-extend-base-empty-reason', state_check(), b'base state must have only its R1.6b-D1 ledger row'))
            reset_state(); (tree / branch_path).write_bytes(decided); set_row(data['sign_extend_amendment']['new_sha256'], '#1896', '')
            state_plants.append(('sign-extend-new-empty-reason', state_check(), b'#1896 must name only sign_extend'))
            duplicated = before + before[before.find(b'[9007199254740865, "int"]'):]
            planted = json.loads(json.dumps(data)); planted['sign_extend_amendment']['base_sha256'] = sha(duplicated)
            reset_state(); set_row(sha(duplicated), 'R1.6b-D1')
            state_plants.append(('sign-extend-duplicate-decision-site', state_check(planted, duplicated),
                                 b'base does not contain the two decision sites exactly once'))
            # A later accepted path remains untouched because reset_state starts
            # from the current ledger rather than the decision anchor's ledger.
            reset_state(); ledger = (tree / ledger_path).read_text(); heading, section = ledger.split('## Frozen .branch amendments\n', 1)
            table, suffix = section.split('\n## ', 1)
            table += '\n| `tests/phase2/builtins/later.branch` | `' + sha(b'later\n') + '` | LATER | simulated later accepted path |'
            (tree / ledger_path).write_text(heading + '## Frozen .branch amendments\n' + table + '\n## ' + suffix)
            require(state_check().returncode == 0, 'self-test BASE state rejected a later accepted ledger path')
            print('float-amend-self-test: sign-extend-later-ledger positive PASS')
            for label, planted, message in state_plants:
                require(planted.returncode == 1 and message in planted.stderr,
                        'self-test plant survived: ' + label)
                print('float-amend-self-test: %s rejected PASS' % label)
                count += 1
        finally:
            subprocess.run(['git', '-C', str(root), 'worktree', 'remove', '--force', str(tree)],
                           capture_output=True)
        print('float-amend-self-test: positive=3 rejected=%d PASS' % count)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--root', type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument('--metadata', type=Path)
    parser.add_argument('--candidate-dir', type=Path, help='isolated directory containing exactly the derived candidate .branch files')
    parser.add_argument('--observations', action='append', help='derive from PROFILE=DIR gate transcripts; repeat for all four profiles')
    parser.add_argument('--population-output', type=Path, help='write the derived population JSON; never changes expectations')
    parser.add_argument('--baseline-binary', type=Path, help='also execute source-bound kind witnesses on the pre-N6 binary')
    parser.add_argument('--binary', type=Path, help='also execute source-bound kind witnesses on the candidate binary')
    parser.add_argument('--self-test', action='store_true', help='one-time planted-fault calibration; never modifies the checkout')
    args = parser.parse_args()
    metadata = args.metadata or args.root / 'tests/phase2/r17_float_text.json'
    try:
        if args.observations:
            require(args.population_output is not None, 'derive needs --population-output')
            derive(args.root, args.observations, args.population_output)
        elif args.self_test:
            self_test(args.root, metadata)
        else:
            check(args.root, metadata, args.candidate_dir, args.baseline_binary, args.binary)
    except (OSError, ValueError, KeyError, IndexError, TypeError, subprocess.TimeoutExpired) as error:
        print('FAIL: float-amend: ' + str(error), file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
