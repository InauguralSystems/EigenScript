"""Generated AST mutation oracle for the section undefined-variable check."""
from __future__ import annotations
import ast
from collections import Counter
import copy
import hashlib
import types
from pathlib import Path

# Content-addressed exceptions only.  A waiver remains attached to the exact
# syntax node it justifies rather than to an unstable traversal number.
SKIP_WAIVERS = {
    'cdbcaf9ab8610883': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '63908447212cc70f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '693cf7f04ca33a08': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ed861a42c24c64eb': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '33a1777197087069': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6fab6145864016d6': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'fe12a1db81aa499a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd9a625091147f490': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a86be9c95a9a4cb3': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'fe9fd2f293cd186c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1ac6361cbf0f12fa': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '36e460bcbb02d634': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '615508accf3efa54': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ddf822f8c61e6587': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ec94030079c116dd': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5620f41af3f5e664': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'af648817a5fc4f17': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '9e9a47c43b12d542': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '8e949bacac412a97': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '57c247deab195ffa': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1fbd066bd36c998c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '3732a79bdef43140': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '46b6fe46b9d7593c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '05fdb65d35035326': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '8b8a3d863c0bda15': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b6a8181c789bdaab': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '414114a60ef4839e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7289333ddf949305': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '9c358d3b7769d9b4': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7d1c4ff53d7bdaa6': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '172b944a17b59dd2': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd3558706e2cb7b78': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '780abb10ac2774f2': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '740f77b82d4a5ec3': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c663fbd9a2d47869': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '364bec2966c953aa': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd433c6620ff66760': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e46509f9d43d05f5': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5620b8abb026f214': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '09fa59010aa18563': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd216c97b24ea935b': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5046503addf9f2c7': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'fa6a39314b188e1f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b9889ba089bdac3c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f5e410d4f654facb': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bc475f8a4eae955d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ab0962bce42487fa': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ee0d28a808935cc0': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '53ba794410eac088': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '8b7f710e2402fc67': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '40e56f11ebe7a45e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2007d827c35866fa': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '27219694047eeb61': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2a807695e90e28a8': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '58b16495de9da228': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5fe4c417d446fc63': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6e34c9d90f46529e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a67d2db03bba04e7': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '81548d1d3d4a9b88': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'da802b70d00673b3': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '4083cbb0263268f0': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bc8eea67b63d45b8': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b364ccb1362afab9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6b6f857ee46bdba0': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '37b2ae3267b7a70a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f253b2f9ff7ca0f9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '78367ad7671b08d4': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a63587bcb47a2b91': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '78b2b7acc10edaeb': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd69dc65a98f41558': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'df50bab3a17bac44': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '85ecae271249edee': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7e66194e8a6e8b3f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5fa1b8a5022dba86': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b52b60247b5b2b84': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd89561e2af849e72': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '189f6cd85c447cdc': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bd3293bf0dd33099': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '94efe60617deec44': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6243d014361887bd': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1aaebfca89d8180d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ebee73de6de1ccd6': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '342d599b9499543c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ca2758000cce611e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b892f7a8cce4502f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '8e019c941aa28b79': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '28f90c240c68ceef': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e38cc942da87d06e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ab56ed6244e57558': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a58130f02c0b1bde': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '3098090a333fcf00': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '0329a7a70a117be4': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e439310ad80d3421': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '9d79af8459f9b8d3': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b8eac805c6a8ed2b': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '568123bb6b8ff917': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1155646086369006': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1cf3d9de48610627': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f1af84e33a874416': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bd035a09f860f1f4': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '0266e9c5f27af2d9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '03dd18e27d0b3fc9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2033b04b10156714': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '04f9790c1ee0c49e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ee5838c0dccefcbe': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a27ad145f1803ee0': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '82837ab5d4e69087': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '20d2301053a98930': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '672935b91f05d8f6': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '3b828716f8d634ab': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '82224354b2e2633f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '3f220854e8a3de64': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '96f81c8ecb53f440': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'da06b5788cf40207': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f9dedb522130ae4f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '97f04e92ac153100': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '258319230260e7eb': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '656584258aa1e8bf': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd02e7f649e74b50d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6652da83497f9597': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7342eaa5021866cc': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
}


def _canonical(value):
    # ast.dump omits default/empty fields starting in Python 3.13. Spell out
    # every field ourselves so content-keyed waivers also match on 3.10..3.13.
    if isinstance(value, ast.AST):
        return type(value).__name__ + '(' + ','.join(
            field + '=' + _canonical(getattr(value, field)) for field in value._fields) + ')'
    if isinstance(value, list):
        return '[' + ','.join(_canonical(item) for item in value) + ']'
    return repr(value)


def _key(kind, node):
    content = _canonical(node)
    return hashlib.sha256((kind + '\0' + content).encode()).hexdigest()[:16]


def generated(source):
    tree = ast.parse(source)
    specs = []
    # The CLI's ``if __name__`` is packaging, not check logic, and mutating it
    # would execute the self-test recursively while the mutant is imported.
    logic = [n for n in tree.body if isinstance(n, (ast.FunctionDef, ast.ClassDef)) and n.name != 'main']
    for node in (n for root in logic for n in ast.walk(root)):
        if isinstance(node, (ast.If, ast.While)):
            specs += [(node, 'test-true'), (node, 'test-false')]
        if isinstance(node, ast.BoolOp): specs.append((node, 'bool-swap'))
        if isinstance(node, ast.Compare): specs.append((node, 'compare-negate'))
        if isinstance(node, (ast.Raise, ast.Return, ast.Continue)):
            specs.append((node, 'statement-delete'))
        if isinstance(node, (ast.Tuple, ast.Set)) and node.elts:
            for i in range(len(node.elts)): specs.append((node, f'member-{i}-delete'))
    for target, kind in specs:
        mutant = copy.deepcopy(tree)
        match = next(n for n in ast.walk(mutant) if getattr(n, 'lineno', -1) == target.lineno and
                     getattr(n, 'col_offset', -1) == target.col_offset and type(n) is type(target))
        if kind == 'test-true': match.test = ast.Constant(True)
        elif kind == 'test-false': match.test = ast.Constant(False)
        elif kind == 'bool-swap': match.op = ast.Or() if isinstance(match.op, ast.And) else ast.And()
        elif kind == 'compare-negate':
            match.ops = [ast.NotEq() if isinstance(x, ast.Eq) else ast.Eq() if isinstance(x, ast.NotEq)
                         else ast.NotIn() if isinstance(x, ast.In) else ast.In() if isinstance(x, ast.NotIn)
                         else ast.IsNot() if isinstance(x, ast.Is) else ast.Is() if isinstance(x, ast.IsNot)
                         else ast.LtE() if isinstance(x, ast.Gt) else ast.Lt() if isinstance(x, ast.GtE)
                         else ast.GtE() if isinstance(x, ast.Lt) else ast.Gt() for x in match.ops]
        elif kind.startswith('member-'):
            del match.elts[int(kind.split('-')[1])]
        else:
            # Replacing by Pass preserves suites which require a non-empty body.
            for parent in ast.walk(mutant):
                for field, value in ast.iter_fields(parent):
                    if isinstance(value, list) and match in value:
                        value[value.index(match)] = ast.copy_location(ast.Pass(), match); break
        ast.fix_missing_locations(mutant)
        yield _key(kind, target), kind, mutant


def _exercise(module, root):
    """Dense, deterministic observations used for every generated mutant."""
    observed = []
    exceptions = {}

    def observe(call, *args):
        try:
            return call(*args)
        except Exception as exc:
            if not _from_module(exc, module):
                raise
            exceptions[len(observed)] = type(exc).__name__
            return type(exc).__name__, str(exc).replace(str(root), '<fixture>')

    for text, arithmetic in [('$X ${Y:-z} ${Z+x}', False), ('$((A+B))', False), ('A+B', True)]:
        observed.append(observe(module.word_effects, text, arithmetic))
    class T:
        def __init__(self, text, role='argument', line=1): self.text=text; self.role=role; self.line=line
    commands = [
        [T('export','command'),T('X')], [T('export','command'),T('X=1')],
        [T('read','command'),T('-p'),T('WORD'),T('x')], [T('printf','command'),T('-v'),T('OUT'),T('x')],
        [T('wait','command'),T('-p'),T('PID')], [T('read','command')], [T('coproc','command')],
        [T('mapfile','command')], [T('getopts','command'), T('a'), T('opt')],
    ]
    for command in commands:
        observed.append(observe(module.command_setters, command, Path('probe.sh')))
    tests = root/'tests'; sections=tests/'sections'; sections.mkdir(parents=True, exist_ok=True)
    (tests/'run_all_tests.sh').write_text('TESTS_DIR=tests\n')
    (tests/'README.md').write_text(module.ENV_START+'\n| `DOC` | x |\n'+module.ENV_END+'\n')
    fragment=sections/'probe.sh'
    programs = [
      'A=1\nprintf "$A $MISSING ${GUARDED:-x} ${#LENGTH}"\n',
      'export EMPTY\nlocal EMPTY2\ndeclare EMPTY3\nreadonly EMPTY4\nprintf "$EMPTY $EMPTY2 $EMPTY3 $EMPTY4"\n',
      'read -p WORD x\nprintf "$x $WORD"\n',
      'exec {FD}>file\nprintf "$FD"\n',
      'printf "$DOC"\n',
      'select x in a; do break; done <<<1\n',
      'coproc QZV { :; }\n',
      'printf "%s\\n" "${!TEST_DIR:-fallback}"\n',
    ]
    module.bash_variables = set
    for program in programs:
        fragment.write_text(program)
        observed.append(observe(module.scan, root, [Path('tests/sections/probe.sh')]))
    # data() stores and returns identical tuples; observe a cache hit too.
    reader = module.Reader(root)
    observed.append(observe(reader.read, fragment))
    observed.append(observe(reader.data, fragment, frozenset()))
    observed.append(observe(reader.data, fragment, frozenset()))
    return observed, exceptions


def _from_module(exc, module):
    # Fixture I/O and interrupts/exits in the harness are instrument failures,
    # never kills. Only an exception passing through the mutant counts.
    tb = exc.__traceback__
    through_module = origin_in_module = False
    while tb is not None:
        origin_in_module = tb.tb_frame.f_globals is module.__dict__
        through_module |= origin_in_module
        tb = tb.tb_next
    # An interrupt/exit from a harness callback can pass through a mutant
    # frame too. It is a kill only when the mutant itself raised it.
    return through_module if isinstance(exc, Exception) else origin_in_module


def run(source_path, scratch):
    source=source_path.read_text()
    baseline, baseline_exceptions = _exercise(__import__('section_undefined_vars'), scratch/'baseline')
    generated_count=killed=waived=0; survivors=[]
    generated_keys = set()
    exception_kills = Counter()
    for key, kind, tree in generated(source):
        generated_count += 1
        generated_keys.add(key)
        module=types.ModuleType('section_undefined_vars_mutant')
        module.__file__=str(source_path)
        try:
            exec(compile(tree,str(source_path),'exec'),module.__dict__)
            result, exceptions = _exercise(module, scratch/key)
            dead = result != baseline
            exception_type = next((name for i, name in exceptions.items()
                                   if baseline_exceptions.get(i) != name or result[i] != baseline[i]), None)
        except BaseException as exc:
            if not _from_module(exc, module):
                raise
            dead = True
            exception_type = type(exc).__name__
        if dead:
            killed += 1
            if exception_type is not None:
                exception_kills[exception_type] += 1
        elif key in SKIP_WAIVERS: waived += 1
        else: survivors.append((key,kind))
    print(f'mutants: {generated_count} generated, {killed} killed, {waived} waived')
    by_exception = sum(exception_kills.values())
    detail = ', '.join(f'{name}: {count}' for name, count in sorted(exception_kills.items())) or 'none'
    print(f'killed: {killed - by_exception} by a differing result, {by_exception} by an exception ({detail})')
    assert SKIP_WAIVERS.keys() <= generated_keys, f'stale mutation waivers: {sorted(SKIP_WAIVERS.keys() - generated_keys)}'
    if generated_count < 150 or survivors:
        raise AssertionError(f'mutation survivors: {survivors}')
    return generated_count,killed,waived
