#!/usr/bin/env python3
"""Exercise package requirements against an offline, locked git dependency."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HTTP_PROBE = """try:
    http_route of ["GET", "/probe", "ok"]
    print of "available"
catch err:
    print of err.message
"""
IMPORT = """try:
    import needs
    print of (type of needs)
catch err:
    print of err.kind
    print of err.message
"""


def require(condition, detail):
    if not condition:
        raise AssertionError(detail)


def run(binary, cwd, *args, status=0):
    result = subprocess.run([binary, *args], cwd=cwd, text=True, timeout=30,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    # A sanitizer failure can have the same exit code as a refused install.
    classifier = Path(__file__).with_name('lsan_classify.sh')
    verdict = subprocess.check_output(
        ['sh', '-c', '. "$1" && lsan_classify_name "$(cat)"', 'pkg', classifier],
        input=result.stdout, text=True, timeout=5)
    require(result.returncode == status and verdict.strip() == 'none',
            f'{args}: wanted rc={status}, got rc={result.returncode}\n{result.stdout}')
    return result.stdout


def fixture(root, manifest, symlink):
    source = root / 'source'
    project = root / 'project'
    checkout = project / 'eigs_modules/needs'
    source.mkdir()
    project.mkdir()

    def git(*args):
        return subprocess.check_output(['git', *args], cwd=source, text=True).strip()

    git('init', '-q', '-b', 'main')
    entry = source / 'needs.eigs'
    if symlink:
        (source / 'src').mkdir()
        entry.symlink_to('src/entry.eigs')
    entry.write_text('print of "body ran"\n')
    if manifest is not None:
        (source / 'eigs.json').write_text(json.dumps({'name': 'needs', **manifest}))
    git('add', '.')
    git('-c', 'user.email=test@example.com', '-c', 'user.name=Test', 'commit', '-qm', 'fixture')
    dep = {'git': source.as_uri(), 'tag': 'main'}
    lock = dict(dep, commit=git('rev-parse', 'HEAD'), tree=git('rev-parse', 'HEAD^{tree}'))
    (project / 'eigs.json').write_text(json.dumps({'deps': {'tester/needs': dep}}))
    (project / 'eigs.lock.json').write_text(json.dumps({'tester/needs': lock}))
    # Provide a clean, independently pinned checkout even when install refuses.
    shutil.copytree(source, checkout, symlinks=True)
    (checkout / '.git/prior').touch()
    return project, checkout


def check(binary, root, manifest, errors, version, symlink=False):
    project, checkout = fixture(root, manifest, symlink)
    lock = project / 'eigs.lock.json'
    original = lock.read_bytes()

    def diagnostics(output):
        for error in errors:
            lines = [line for line in output.splitlines() if error in line]
            require(len(lines) == 1 and 'needs' in lines[0], f'expected {error!r} once: {output}')
        require(f'running EigenScript {version} (capabilities:' in output, output)

    for action in ('install', 'verify'):
        output = run(binary, project, '--pkg', action, status=int(bool(errors)))
        require('body ran' not in output, output)
        if errors:
            diagnostics(output)
            require((checkout / '.git/prior').exists(), 'refusal replaced active checkout')
            require(lock.read_bytes() == original, 'refusal rewrote lockfile')
            require(not list(project.glob('.eigs_modules.install.*')), 'left staging directory')
        else:
            require(not (checkout / '.git/prior').exists(), 'did not activate new checkout')
            require(('Installed' if action == 'install' else 'Verified') + ' 1 package' in output, output)

    script = project / 'main.eigs'
    script.write_text(IMPORT)
    output = run(binary, project, script)
    if not errors:
        require(output == 'body ran\ndict\n', output)
        return
    require(output.startswith('io\n') and 'body ran' not in output and 'dict' not in output.splitlines(), output)
    diagnostics(output)
    if symlink:
        # A local file under a different name can prime the realpath cache.
        # Importing the package must still consult its own root manifest.
        (project / 'alias.eigs').symlink_to(checkout / 'src/entry.eigs')
        script.write_text('import alias\nprint of (type of alias)\n' + IMPORT)
        cached = run(binary, project, script)
        require(cached == 'body ran\ndict\n' + output, cached)


def direct_checks(binary, root, version):
    path = root / 'eigs.json'
    cases = [
        ({}, None),
        ({'eigenscript': version}, None),
        ({'eigenscript': '=' + version}, None),
        ({'eigenscript': ' >0.0.0 , <999.0.0 '}, None),
        ({'eigenscript': '>' + version}, 'requires eigenscript'),
        ({'eigenscript': '>0.0.0,<0.0.0'}, 'requires eigenscript'),
        ({'eigenscript': '>=0.0'}, 'eigenscript'),
        ({'eigenscript': '>=0.0.0,'}, 'eigenscript'),
        ({'eigenscript': 42}, 'requires'),
        ({'capabilities': 'http'}, 'requires'),
        ({'capability': ['http']}, 'requires'),
        (['unknown'], 'unknown capability'),
        ([False], 'requires'),
        (None, 'requires'),
    ]
    for req, reason in cases:
        path.write_text(json.dumps({'requires': req}))
        output = run(binary, root, '--pkg', 'check', 'needs', path, status=int(bool(reason)))
        if reason:
            require('package needs' in output and reason in output, f'{req!r}: {output}')
    path.write_text('{}trailing')
    output = run(binary, root, '--pkg', 'check', 'needs', path, status=1)
    require('package needs' in output and 'invalid eigs.json' in output, output)
    return len(cases) + 1


def main(binary):
    version = run(binary, None, '--version').strip()
    # Ask a real HTTP builtin, independently of the manifest capability probe.
    http = run(binary, None, '-e', HTTP_PROBE).strip()
    require(http == 'available' or 'HTTP capability unavailable' in http, http)
    missing = [] if http == 'available' else ['requires http (make server)']
    future = '>=999.0.0'
    too_new = ['requires eigenscript ' + future]
    cases = [
        ('no manifest', None, []),
        ('no requirements', {}, []),
        ('empty list', {'requires': []}, []),
        ('HTTP shorthand', {'requires': ['http']}, missing),
        ('HTTP object', {'requires': {'eigenscript': '>=' + version,
                                      'capabilities': ['http']}}, missing),
        ('version', {'requires': {'eigenscript': future}}, too_new),
        ('version and HTTP', {'requires': {'eigenscript': future,
                                           'capabilities': ['http']}}, too_new + missing),
        ('inclusive range', {'requires': {'eigenscript': f'>={version},<={version}'}}, []),
        ('exclusive bound', {'requires': {'eigenscript': '<' + version}},
         ['requires eigenscript <' + version]),
        ('symlink', {'requires': {'eigenscript': future}}, too_new),
    ]
    passed = 0
    for name, manifest, errors in cases:
        with tempfile.TemporaryDirectory() as tmp:
            try:
                check(binary, Path(tmp), manifest, errors, version, symlink=name == 'symlink')
                passed += 1
            except AssertionError as exc:
                print(f'{name} failed: {exc}')
    with tempfile.TemporaryDirectory() as tmp:
        direct = direct_checks(binary, Path(tmp), version)
    print(f'PKG_REQUIRES: {passed} passed, {len(cases) - passed} failed, {direct} CLI checks')
    return int(passed != len(cases))


if __name__ == '__main__':
    sys.exit(main(Path(sys.argv[1]).resolve()))
