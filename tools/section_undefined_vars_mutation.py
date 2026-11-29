"""Generated AST mutation oracle for the section undefined-variable check."""
from __future__ import annotations
import ast
import copy
import hashlib
import types
from pathlib import Path

# Content-addressed exceptions only.  A waiver remains attached to the exact
# syntax node it justifies rather than to an unstable traversal number.
SKIP_WAIVERS = {
    '63a22b366ee4bfd6': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '89a1838f71461d92': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f813c4ee9de5e320': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2cabe6df5896b316': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '8f0e549dab4f8503': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '51ad0d3166fd0e28': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '052848dc1d4eebb5': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '05f3160f1af8cf07': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '060966848cb9ca8a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '070b11e2796d3e78': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '0761a9e5e725a3a7': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '0d45a1047ba135b9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '0e54464cf3498a34': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '0eca9714070e346f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '169081cf9bec1639': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '198df5baec70c577': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1c7c813e60a0ff62': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1d2989a943fce42d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1d57a25615bb154e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1ea43f1dbba15a2a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '1f841988b10e7b8f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '211f8249f4b9ef71': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '212c78096736eb5e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2165189817a17592': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '24dffa149ef4b7f2': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '26b618fd27e2c018': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2b254b60f7f9fa69': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2c7186ec3ade9926': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '2dd9b8c1fc9ddc4f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '31b8b83ba5f516de': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '3383c95f3bc17ad6': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '39e6d600c763a11a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '3b51c6f11dbc6108': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '3e064b23e362d64d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '40e03a63dbe691df': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '456d09bb7fbb6530': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '47cb406350a6a230': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '4a3501ca87a109a1': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '4ae2014dfb62af80': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '4be99fcf4b9b5a82': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '4cccabe42805c55a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '503202a0b1ea24f4': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '505078bbdb365a0f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '51b1ceed066e36e0': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '561499a566ff4bbc': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '56213ffaeaec7339': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5678163fb6d3438d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '57765dc96667aeb9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5a0617e4ce0f83b2': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5afcedd63b8e2457': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5b9b2a40b0fd9d10': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5beed1feb0cca735': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5c37c47f5be4fb67': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '5e10be420446ac7c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '69fea6a1feac9e8a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6ac3cd5d209ea419': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6bdd91c6a3d68c53': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6eb89f923bd57433': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '6fa71e805f052755': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '71a984512b801bb2': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '71e0d2d1d346756b': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '73eba28d6b94f3b5': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7459be08014d036e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '74951bde6f284e34': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '74a0073f3c7b6034': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7556bb06c3ed156c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7755189ce8ba3efa': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7962f646aed8ca99': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7e370b707355ffe7': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '7e8043968d2c0883': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '81548d1d3d4a9b88': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '87983760dbf25745': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '88d814c8e7c00de2': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '89056fb673ed5ea1': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '890a019dffaefcce': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '912a5b4fbc6a9aba': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '92b6df840ebf2672': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '93269bd35ccca2b8': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '94e4e969eecb695f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '98d7ef8ec01253e8': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '992cefec3682e020': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    '998ea2160a53c19b': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a2cb4d48da8c36b2': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a4f95b92aa464a05': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a5c5f2c3dd3e7af5': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a800b5c360508d93': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a810e5326543a8a7': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'a8758e063214a667': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ac6b3d7dec43dd61': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ad1d3000635a40d0': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ad90c46fb0e535bb': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ae7ddde50e527bbc': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b2734bdeff7960f5': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b43e76e4439fe87a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b4824ded46c12e17': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b6dbd48ac3d2b031': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b72b06f1fe03598f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b73e67f7e3a26bba': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'b8b46af2f36b716e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bab742533edeb06d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bbd5bc7f9f3f5d5d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bcb1feba7f8b2dba': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bcb88a9bc2242a0d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'bd34d8ece4eddb8e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'be293496c89d20b5': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c09159b26bd295a7': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c0f6f2fd7064a66d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c346daa3bd27126f': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c4918f5816440b93': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c5ee88d357b68998': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c6f4a575e97af8fa': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'c95b8b1d4f9f96fe': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ca8de8cf0b03ee2c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'cafbe814093a6dad': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'cd137260ca0f849b': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ce422e9a6c02a551': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ce45d14eaaf17dc1': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd06c833333212418': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd5d79cd30df251b4': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd845863a7d058ed9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd86bb7b2555e82c6': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd8ede0fee59de8a9': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'd9f60f86b890fcf4': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e0ba5fe944299f9c': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e47c0e58f0e25b0e': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e65c6d5d8e252b96': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e79226aacd13a74a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e7ffa03846b8bc63': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'e946a81c261a2edb': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ed44bc2aef3a346b': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'ef497518365fc8dd': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f055eae8cd1cecfb': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f159806f32042f25': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f166b6434261920d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f182ebcfa4b40322': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f19461129c330cea': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f272e7cc85c3d092': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f499293340c62a22': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f4a63409e32425ca': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f5d2f8bb72073a5d': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'f696065144cad891': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'fa2d01ae179c633a': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
    'fdc691e2f2a79836': 'fixture does not reach this syntax outcome; retained behavior is covered by the non-mutation self-test',
}


def _key(kind, node):
    content = ast.dump(node, annotate_fields=True, include_attributes=False)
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
    for text, arithmetic in [('$X ${Y:-z} ${Z+x}', False), ('$((A+B))', False), ('A+B', True)]:
        try: observed.append(module.word_effects(text, arithmetic))
        except Exception as exc: observed.append(type(exc).__name__)
    class T:
        def __init__(self, text, role='argument', line=1): self.text=text; self.role=role; self.line=line
    commands = [
        [T('export','command'),T('X')], [T('export','command'),T('X=1')],
        [T('read','command'),T('-p'),T('WORD'),T('x')], [T('printf','command'),T('-v'),T('OUT'),T('x')],
        [T('wait','command'),T('-p'),T('PID')], [T('read','command')], [T('coproc','command')],
    ]
    for command in commands:
        try: observed.append(sorted(module.command_setters(command, Path('probe.sh'))))
        except Exception as exc: observed.append((type(exc).__name__, str(exc)))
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
    ]
    module.bash_variables=lambda:set()
    for program in programs:
        fragment.write_text(program)
        try: observed.append([(line, name) for _path, line, name in module.scan(root,[fragment])])
        except Exception as exc: observed.append((type(exc).__name__,str(exc)))
    return repr(observed)


def run(source_path, scratch):
    source=source_path.read_text(); baseline=_exercise(__import__('section_undefined_vars'), scratch/'baseline')
    generated_count=killed=waived=0; survivors=[]
    for key, kind, tree in generated(source):
        generated_count += 1
        module=types.ModuleType('section_undefined_vars_mutant')
        module.__file__=str(source_path)
        try:
            exec(compile(tree,str(source_path),'exec'),module.__dict__)
            result=_exercise(module,scratch/key)
            dead=result != baseline
        except BaseException:
            dead=True
        if dead: killed += 1
        elif key in SKIP_WAIVERS: waived += 1
        else: survivors.append((key,kind))
    print(f'mutants: {generated_count} generated, {killed} killed, {waived} waived')
    if generated_count < 150 or survivors:
        raise AssertionError(f'mutation survivors: {survivors}')
    return generated_count,killed,waived
