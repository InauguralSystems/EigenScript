#!/usr/bin/env python3
"""Offline package graphs for --pkg install, verify and direct dev operations."""
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from test_pkg_requires import run  # checks diagnostics even on expected failures


def git(path, *args):
    return subprocess.check_output(
        ['git', '-c', 'user.email=test@example.com', '-c', 'user.name=Test', *args],
        cwd=path, text=True, timeout=15).strip()


def commit(path, content):
    (path / f'{path.name}.eigs').write_text(content)
    git(path, 'add', '.')
    git(path, 'commit', '-qm', 'fixture')
    return git(path, 'rev-parse', 'HEAD')


class PackageGraph(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.project = self.root / 'app'
        self.project.mkdir()
        self.manifest = self.project / 'eigs.json'
        self.lock = self.project / 'eigs.lock.json'
        self.modules = self.project / 'eigs_modules'

    def pkg(self, *args, status=0):
        return run(BINARY, self.project, '--pkg', *args, status=status)

    def source(self, name, *, pins=None, content='value is 41\n', **manifest):
        path = self.root / name
        path.mkdir()
        git(path, 'init', '-q', '-b', 'main')
        (path / 'eigs.json').write_text(json.dumps({'name': name, **manifest}))
        if pins:
            (path / 'eigs.lock.json').write_text(json.dumps(pins))
        commit(path, content)
        return {'git': path.as_uri(), 'tag': 'main'}

    def test_dev_add_move_refresh_and_omit(self):
        spec = self.source('kit')
        name = 'org/kit'
        self.pkg('add', name, spec['git'], 'main')
        git(self.root / 'kit', 'tag', 'initial')
        for flags, tag in [(('--dev',), 'initial'), ((), 'main')]:
            self.pkg('add', *flags, name, spec['git'], tag)
            manifest = json.loads(self.manifest.read_text())
            self.assertNotIn(name, manifest['deps'])
            self.assertEqual(manifest['dev_deps'], {name: dict(spec, tag=tag)})
            self.assertIs(json.loads(self.lock.read_text())[name]['dev'], True)
        self.assertRegex(self.pkg('list'), r'org/kit.*\[dev\]')
        new = commit(self.root / 'kit', 'value is 42\n')
        self.pkg('update', name)
        self.assertEqual(json.loads(self.manifest.read_text()), manifest)
        entry = json.loads(self.lock.read_text())[name]
        self.assertEqual(entry['commit'], new)
        self.assertIs(entry['dev'], True)

        self.pkg('install')
        self.assertTrue((self.modules / 'kit').is_dir())
        (self.modules / 'kit/kit.eigs').write_text('changed')
        self.pkg('verify', status=1)
        self.pkg('verify', '--no-dev')
        self.pkg('install', '--no-dev')
        self.assertFalse((self.modules / 'kit').exists())
        self.assertEqual(json.loads(self.lock.read_text())[name], entry)

    def test_new_dev_dependency(self):
        spec = self.source('kit')
        self.pkg('add', '--dev', 'org/kit', spec['git'], 'main')
        manifest = json.loads(self.manifest.read_text())
        self.assertEqual(manifest.get('deps', {}), {})
        self.assertEqual(manifest['dev_deps'], {'org/kit': spec})
        self.assertIs(json.loads(self.lock.read_text())['org/kit']['dev'], True)

    def test_move_runtime_graph_to_dev(self):
        child = self.source('child')
        parent = self.source('parent', deps={'org/child': child})
        self.manifest.write_text(json.dumps({'deps': {'org/parent': parent}}))
        self.pkg('install')
        original = json.loads(self.lock.read_text())['org/child']['commit']
        self.pkg('add', '--dev', 'org/parent', parent['git'], 'main')
        commit(self.root / 'child', 'value is 0\n')
        self.pkg('install', '--no-dev')
        self.assertFalse(list(self.modules.iterdir()))
        saved = json.loads(self.lock.read_text())['org/child']
        self.assertIs(saved['dev'], True)
        self.assertEqual(saved['commit'], original)
        self.pkg('install')
        self.assertEqual(git(self.modules / 'child', 'rev-parse', 'HEAD'), original)
        self.pkg('verify')

    def test_default_branch_spellings(self):
        spec = self.source('kit')
        original = git(self.root / 'kit', 'rev-parse', 'HEAD')
        for tag in ('', None, 'omitted'):
            request = {'git': spec['git']}
            if tag != 'omitted':
                request['tag'] = tag
            self.manifest.write_text(json.dumps({'deps': {'org/kit': request}}))
            self.pkg('install')
            self.pkg('verify')
            self.assertEqual(git(self.modules / 'kit', 'rev-parse', 'HEAD'), original)
            if tag == '':
                commit(self.root / 'kit', 'value is 0\n')

    def test_duplicate_root_entry(self):
        spec = self.source('kit')
        deps = {'org/kit': spec}
        self.manifest.write_text(json.dumps({'deps': deps, 'dev_deps': deps}))
        for args in [('help',), ('list',), ('install',), ('install', '--no-dev'), ('verify',),
                     ('verify', '--no-dev'), ('update',), ('check', 'app', '.'),
                     ('add', 'org/kit', spec['git'], 'main')]:
            with self.subTest(args=args):
                self.assertIn('org/kit', self.pkg(*args, status=1))

    def test_shared_and_development_only_paths(self):
        shared = self.source('shared')
        tool = self.source('tool')
        dev = self.source('kit', deps={'org/shared': shared, 'org/tool': tool})
        # A package may see its sibling, but the lookup must stop at the app.
        outside = self.root / 'eigs_modules/outsideproject'
        outside.mkdir(parents=True)
        (outside / 'outsideproject.eigs').write_text('print of "wrong root"\n')
        prod = self.source('client', deps={'org/shared': shared},
                           dev_deps={'org/unused': self.source('unused')},
                           content="""import shared
answer is shared.value + 1
try:
    import outsideproject
catch err:
    print of err.kind
""")
        self.manifest.write_text(json.dumps({'dev_deps': {'org/kit': dev},
                                             'deps': {'org/client': prod}}))
        self.pkg('install')
        names = {'shared', 'tool', 'kit', 'client'}
        self.assertEqual({p.name for p in self.modules.iterdir()}, names)
        lock = json.loads(self.lock.read_text())
        self.assertEqual(set(lock), {'org/' + name for name in names})
        for name in names:
            entry = lock['org/' + name]
            self.assertIs(entry.get('dev', False), name in {'kit', 'tool'})
            self.assertEqual(entry['commit'], git(self.root / name, 'rev-parse', 'HEAD'))
        self.pkg('verify')
        (self.modules / 'tool/tool.eigs').write_text('changed')
        self.pkg('verify', status=1)
        self.pkg('verify', '--no-dev')
        (self.modules / 'shared/shared.eigs').write_text('changed')
        self.pkg('verify', '--no-dev', status=1)

        # Moving the transitive branch must not move the locked dependency.
        commit(self.root / 'shared', 'value is 0\n')
        self.pkg('install', '--no-dev')
        self.assertEqual({p.name for p in self.modules.iterdir()}, {'client', 'shared'})
        self.assertEqual(json.loads(self.lock.read_text())['org/tool'], lock['org/tool'])
        self.pkg('verify', '--no-dev')
        script = self.project / 'main.eigs'
        script.write_text('import client\nprint of client.answer\n')
        self.assertEqual(run(BINARY, self.project, script), 'io\n42\n')

    def rejected_install(self, deps, *messages):
        self.manifest.write_text(json.dumps({'deps': deps}))
        self.modules.mkdir(exist_ok=True)
        marker = self.modules / 'prior'
        marker.touch()
        self.lock.write_text('{}\n')
        output = self.pkg('install', status=1)
        self.assertTrue(marker.exists())
        self.assertEqual(self.lock.read_text(), '{}\n')
        self.assertFalse(list(self.project.glob('.eigs_modules.install.*')))
        for message in messages:
            self.assertIn(message, output)

    def test_disagreeing_tags_and_child_locks(self):
        spec = self.source('common')
        path = self.root / 'common'
        first = git(path, 'rev-parse', 'HEAD')
        git(path, 'tag', 'old')
        second = commit(path, 'value is 0\n')
        for locked in (False, True):
            with self.subTest(locked=locked):
                deps = {}
                left, right = ('left', 'right') if locked else ('a', 'b')
                for parent, sha, tag in [(left, first, 'old'), (right, second, 'main')]:
                    request = spec if locked else dict(spec, tag=tag)
                    pins = {}
                    if locked:
                        tree = git(path, 'rev-parse', sha + '^{tree}')
                        pins['org/common'] = dict(spec, commit=sha, tree=tree)
                    deps['org/' + parent] = self.source(
                        parent, deps={'org/common': request}, pins=pins)
                self.rejected_install(deps, *deps, first[:8], second[:8])

        # The same tag on both edges can still disagree when only one
        # parent locks it. Traversal order must not choose the winner.
        floating = self.source('floating', deps={'org/common': spec})
        mixed = {'org/left': deps['org/left'], 'org/floating': floating}
        for order in (mixed, dict(reversed(mixed.items()))):
            self.rejected_install(order, *mixed, first[:8], second[:8])

    def test_distinct_refs_at_one_commit(self):
        spec = self.source('common')
        path = self.root / 'common'
        original = git(path, 'rev-parse', 'HEAD')
        git(path, 'tag', 'initial')
        a = self.source('a', deps={'org/common': dict(spec, tag='initial')})
        b = self.source('b', deps={'org/common': spec})
        self.manifest.write_text(json.dumps({'deps': {'org/a': a}, 'dev_deps': {'org/b': b}}))
        self.pkg('install')
        self.assertEqual(json.loads(self.lock.read_text())['org/common']['commit'], original)
        # The second parent requested main, which must be pinned too.
        commit(path, 'value is 0\n')
        self.pkg('install', '--no-dev')
        self.pkg('install')
        self.assertEqual(git(self.modules / 'common', 'rev-parse', 'HEAD'), original)
        self.pkg('verify')

    def test_cycle(self):
        back = {'git': (self.root / 'a').as_uri(), 'tag': 'main'}
        b = self.source('b', deps={'org/a': back})
        a = self.source('a', deps={'org/b': b})
        self.rejected_install({'org/a': a}, 'cycle')

    def test_leaf_collision(self):
        same = self.source('same')
        a = self.source('a', deps={'x/same': same})
        self.rejected_install({'org/a': a, 'y/same': same}, 'x/same', 'y/same')
        self.manifest.write_text(json.dumps({'deps': {'org/a': a}}))
        self.pkg('install')
        marker = self.modules / 'same/.git/prior'
        marker.touch()
        before = self.manifest.read_bytes(), self.lock.read_bytes()
        output = self.pkg('add', 'y/same', same['git'], 'main', status=1)
        self.assertIn('x/same', output)
        self.assertIn('y/same', output)
        self.assertTrue(marker.exists())
        self.assertEqual((self.manifest.read_bytes(), self.lock.read_bytes()), before)

    def test_transitive_requirements(self):
        future = self.source('future', requires={'eigenscript': '>=999.0.0'})
        a = self.source('a', deps={'org/future': future})
        self.rejected_install({'org/a': a}, 'future', '>=999.0.0')


if __name__ == '__main__':
    BINARY = Path(sys.argv.pop(1)).resolve()
    unittest.main()
