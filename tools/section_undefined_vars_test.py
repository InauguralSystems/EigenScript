#!/usr/bin/env python3
"""Bash execution oracles and calibration for section_undefined_vars (#2544).

The generator only runs builtins and our harmless probe/cat functions. Bash
tracing exposes expansions in [[ ]] as well as command arguments. Cases use a
probe substitution in patterns so bash actually prints the expanded argument.
The marker is numeric so arithmetic can preserve it. Default operands with a
read are activated by leaving their *other* parameter unset.
"""
import contextlib
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import section_undefined_vars_mutation as mutation

import section_undefined_vars as gate

ROOT = Path(__file__).resolve().parents[1]
OUT = Path(os.environ.get('SECTION_VARS_SCRATCH', tempfile.gettempdir()))
SEED = 2544
MARKER = '934567891234567'
PRELUDE = '''probe() { builtin printf '%s\\n' "$@"; }
cat() { local line; while IFS= read -r line; do builtin printf '%s\\n' "$line"; done; }
'''


@contextlib.contextmanager
def scratch(label):
    parent = OUT if OUT.is_dir() else Path(tempfile.gettempdir())
    with tempfile.TemporaryDirectory(prefix='scratch-' + label + '-', dir=parent) as name:
        yield Path(name)


def tree(root, program):
    (root / 'tests/sections').mkdir(parents=True, exist_ok=True)
    (root / 'tests/run_all_tests.sh').write_text('TESTS_DIR=tests\n')
    fragment = root / 'tests/sections/probe.sh'
    fragment.write_text(program)
    return fragment


def bash(program, marker=False, trace=False, parse_only=False, poison=False):
    env = {'PATH': '/usr/bin:/bin', 'LC_ALL': 'C'}
    if marker:
        env['TEST_DIR'] = MARKER + ('+$(probe ' + MARKER + ')' if poison else '')
    result = subprocess.run(['/usr/bin/env', '-i', *[f'{k}={v}' for k, v in env.items()],
                             'bash', '--norc', '--noprofile', *(['-x'] if trace else []), *(['-n'] if parse_only else [])],
                            input=PRELUDE + program, text=True, capture_output=True, timeout=3)
    return result


def read_programs(seed, count=None, rounds=2):
    rng = random.Random(seed)
    leaves = ['TEST_DIR', '$TEST_DIR', '${TEST_DIR}', '${TEST_DIR%nomatch}', '${TEST_DIR/nomatch/replaced}',
              '$((TEST_DIR+0))', '$(( $TEST_DIR + 0 ))', "'$TEST_DIR'", r'\$TEST_DIR',
              "$'literal $TEST_DIR'", '${NO_SUCH:-$TEST_DIR}', '${NO_SUCH-$TEST_DIR}',
              '${NO_SUCH:=$TEST_DIR}', '${NO_SUCH=$TEST_DIR}', '${TEST_DIR:-fallback}',
              '${TEST_DIR-fallback}', '${TEST_DIR:+alternate}', '${TEST_DIR+alternate}',
              '"${NO_SUCH:-\'$TEST_DIR\'}"', '${NO_SUCH:-\'$TEST_DIR\'}']
    # Safe-operator exemptions are a syntactic rule about UNSET variables. For
    # marker execution those six operands instead run with TEST_DIR unset.
    safe = set(leaves[14:18])
    math_operands = ['${NO_SUCH:-TEST_DIR}', '${NO_SUCH-TEST_DIR}', '${NO_SUCH:=TEST_DIR}', '${NO_SUCH=TEST_DIR}', "${NO_SUCH:-'TEST_DIR'}", '${NO_SUCH:-"TEST_DIR"}', "${NO_SUCH:-'$TEST_DIR'}", '${NO_SUCH:-"$TEST_DIR"}', "'${NO_SUCH:-TEST_DIR}'", "'${NO_SUCH:-$TEST_DIR}'", "'TEST_DIR'", '"TEST_DIR"', "'$TEST_DIR'", '\\$TEST_DIR', '\\${NO_SUCH:-$TEST_DIR}', "$'TEST_DIR'", "$'$TEST_DIR'", '${NO_SUCH:-\'$(probe "$TEST_DIR")\'}', '\'$(probe "$TEST_DIR")\'', '${NO_SUCH:+TEST_DIR}', '${NO_SUCH+TEST_DIR}', "'$(probe 'TEST_DIR')'", "${NO_SUCH:-'$(probe 'TEST_DIR')'}", 'TE"ST"_DIR', "$'TE\\x53T_DIR'"]
    safe_math = ['${TEST_DIR:-0}', '${TEST_DIR-0}', '${TEST_DIR:=0}', '${TEST_DIR=0}', '${TEST_DIR:+0}', '${TEST_DIR+0}']
    leaves.extend("$(( " + expr + " +0 ))" for expr in math_operands + safe_math)
    safe.update("$(( " + expr + " +0 ))" for expr in safe_math)
    active = {"$(( " + expr + " +0 ))" for expr in ("${NO_SUCH:+TEST_DIR}", "${NO_SUCH+TEST_DIR}")}
    # Subscripts and offsets occur only within the two claimed math forms.
    index_math = ['arr[TEST_DIR]', '${text:TEST_DIR:1}', '${arr[TEST_DIR]:-0}']
    leaves.extend('$(( ' + expr + ' +0 ))' for expr in index_math)
    wrappers = [lambda x: 'probe ' + x + '\n', lambda x: 'probe "' + x + '"\n',
                lambda x: 'probe "$(probe ' + x + ')"\n',
                lambda x: 'probe `probe ' + x + '`\n',
                lambda x: "cat <<'EOF'\n" + x + '\nEOF\n',
                lambda x: 'probe "$(cat <<\'EOF\'\n' + x + '\nEOF\n)"\n',
                lambda x: 'case x in "$(probe ' + x + ')") :;; *) :;; esac\n',
                lambda x: '[[ ' + x + ' == x ]]\n',
                lambda x: 'probe $( (probe ' + x + ') )\n',
                lambda x: 'cat < <(probe ' + x + ')\n',
                lambda x: "cat < <(cat <<'EOF'\n" + x + '\nEOF\n)\n']
    count = len(leaves) * len(wrappers) * rounds if count is None else count
    programs = []
    for i in range(count):
        leaf = leaves[i % len(leaves)]
        wrap = wrappers[(i // len(leaves)) % len(wrappers)]
        # An additional command substitution layer composes independent nesting.
        program = wrap(leaf)
        if leaf in {'$(( ' + expr + ' +0 ))' for expr in index_math}:
            program = 'text=123; arr=(1)\n' + program
        if leaf in active:
            program = 'NO_SUCH=1\n' + program
        if rng.randrange(3) == 0:
            program = 'probe "$(\n' + program + ')"\n'
        programs.append((program, leaf in safe, leaf in {'$(( ' + expr + ' +0 ))' for expr in index_math}))
    for expr in math_operands + safe_math + index_math:
        for wrapper in ('(( %s +0 ))\n', 'for ((i=%s+0;0;)); do :; done\n'):
            program = wrapper % expr
            if expr in index_math:
                program = 'text=123; arr=(1)\n' + program
            if expr in ('${NO_SUCH:+TEST_DIR}', '${NO_SUCH+TEST_DIR}'):
                program = 'NO_SUCH=1\n' + program
            if rng.randrange(3) == 0:
                program = 'probe "$(\n' + program + ')"\n'
            programs.append((program, expr in safe_math, True))
    assert len(programs) == count + 2 * len(math_operands + safe_math + index_math) > 0
    return programs


def reads_oracle(root, count=None, seed=SEED, module=gate, verbose=True, rounds=2):
    programs = read_programs(seed, count, rounds)
    agreed = examined = 0
    for program, safe, poison in programs:
        fragment = tree(root, program)
        result = bash(program, marker=not safe, trace=True, poison=poison)
        parsed = bash(program, parse_only=True)
        if parsed.returncode:
            raise AssertionError(f'oracle generated invalid shell program:\n{program}\n{parsed.stderr}')
        expected = MARKER in result.stdout + result.stderr
        actual = any(n == 'TEST_DIR' for _, _, n in module.scan(root, [fragment]))
        examined += 1
        agreed += actual == expected
        if actual != expected and verbose:
            print(f'DISAGREEMENT reads expected={expected} actual={actual}\n{program}{result.stdout}{result.stderr}')
    assert examined == len(programs) > 0
    if verbose:
        print(f'reads: {agreed}/{examined} seed={seed}')
    return agreed == examined


SET_SHAPES = [
    ('QZV=1', ''), ('QZV=1 probe x', ''),
    ('(QZV=1)', 'scope: subshell'), ('probe "$(QZV=1)"', 'scope: substitution'),
    ('QZV=1 | probe x', 'scope: pipeline'), ('{ QZV=1; } & wait', 'scope: background'),
    ('f() { QZV=1; }', 'function body counted as set'),
    ('declare QZV=1', ''), ('export QZV=1', ''), ('readonly QZV=1', ''),
    ('read QZV <<<1', ''), ('mapfile QZV <<<1', ''),
    ('for QZV in 1; do :; done', ''), ("printf -v QZV '%s' 1", ''),
    ('(( QZV = 1 ))', ''), ('probe "${QZV:=1}"', ''),
    ('if false; then QZV=1; fi', 'order: unexecuted branch'),
    ('sleep 0 & wait -n -p QZV', ''), ('[[ a =~ a ]]; QZV=("${BASH_REMATCH[@]}")', ''),
]



def sets_oracle(root, module=gate, verbose=True):
    agreed = examined = deliberate = 0
    for shape, reason in SET_SHAPES:
        program = shape + '\nprobe "${QZV-UNSET}"\n'
        result = bash(program)
        assert bash(program, parse_only=True).returncode == 0, (program, result.stderr)
        expected = result.stdout.splitlines()[-1] != 'UNSET'
        fragment = tree(root, shape + '\nprobe "$QZV"\n')
        actual = not any(n == 'QZV' for _, _, n in module.scan(root, [fragment]))
        examined += 1
        if actual != expected and actual and reason:
            deliberate += 1
            if verbose:
                print(f'DELIBERATE sets: {reason}\n{program}')
        elif actual != expected:
            if verbose:
                print(f'DISAGREEMENT sets expected={expected} actual={actual}\n{program}{result.stdout}{result.stderr}')
        else:
            agreed += 1
    assert examined == len(SET_SHAPES) > 0
    if verbose:
        print(f'sets: {agreed}/{examined} agreement, {deliberate} deliberate scope/order approximations')
    return agreed + deliberate == examined



def copy_real_tree(destination):
    destination.mkdir()
    archive = subprocess.run(['git', '-C', str(ROOT), 'archive', 'HEAD'], capture_output=True, check=True)
    subprocess.run(['tar', '-x', '-C', str(destination)], input=archive.stdout, check=True)
    changed = subprocess.check_output(['git', '-C', str(ROOT), 'ls-files'], text=True).splitlines()
    added = subprocess.check_output(['git', '-C', str(ROOT), 'ls-files', '--others', '--exclude-standard'], text=True).splitlines()
    for name in set(changed + added):
        source = ROOT / name
        target = destination / name
        if source.is_file():
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, target)
        elif target.is_file():
            target.unlink()


def run_tool(root, env=None):
    return subprocess.run([sys.executable, str(ROOT / 'tools/section_undefined_vars.py'), '--root', str(root)],
                          text=True, capture_output=True, timeout=15, env=env)


def real_plants(root):
    copy_real_tree(root)
    population = sorted((root / 'tests/sections').glob('*.sh'))
    assert len(population) == len(list((ROOT / 'tests/sections').glob('*.sh'))) > 0
    control = run_tool(root)
    assert control.returncode == 0, control.stdout + control.stderr
    from _shell_tokens import tokenize_file
    chosen = []
    for fragment in population:
        text = fragment.read_text()
        for tok in tokenize_file(text, str(fragment)):
            if tok.subst and '$TESTS_DIR' in tok.text and any('$TESTS_DIR' in b for b in tok.subst):
                chosen.append(('double quote in substitution', fragment, text, text.index('$TESTS_DIR', tok.start), '$TESTS_DIR', '$TEST_DIR'))
                break
        if chosen:
            break
    fragment = root / 'tests/sections/73x-jit-index-set-error-2540.sh'
    text = fragment.read_text()
    chosen.append(('plain command argument', fragment, text, text.index('$TESTS_DIR'), '$TESTS_DIR', '$TEST_DIR'))
    fragment = root / 'tests/sections/0ff-container-slots-1665.sh'
    text = fragment.read_text()
    old = '${EIGS_ACTIVE_VARIANT_RC:-unset}'
    chosen.append(('pass-8 guarded expansion', fragment, text, text.index(old), old,
                   '${EIGS_ACTIVE_VARIANT_R:-unset}'))
    assert len(chosen) == 3
    for label, fragment, text, pos, old, new in chosen:
        original = fragment.read_text()
        fragment.write_text(text[:pos] + new + text[pos + len(old):])
        result = run_tool(root)
        line = text[:pos].count('\n') + 1
        name = 'EIGS_ACTIVE_VARIANT_R' if label.startswith('pass-8') else 'TEST_DIR'
        witness = f'FAIL: {fragment}:{line}: undefined variable {name}'
        assert result.returncode == 1 and witness in result.stdout, (label, result.stdout, result.stderr)
        print(f'  PASS: plant {label}: precheck tools/section_undefined_vars.py red: {witness}')
        fragment.write_text(original)
    assert run_tool(root).returncode == 0


def selftest():
    print('PLAN: 14', flush=True)
    with scratch('selftest') as base:
        real_plants(base / 'real')
        fixture = base / 'fixture'; fixture.mkdir()
        tree(fixture, '').unlink()
        (fixture / 'tests/README.md').write_text(gate.ENV_START + '\n' + gate.ENV_END + '\n')
        result = run_tool(fixture)
        assert result.returncode == 2 and 'empty population' in result.stderr, result
        print('  PASS: vacuity: empty section population exits 2')
        fragment = tree(fixture, 'KNOWN=1\nprobe "$KNOWN"\n')
        assert gate.scan(fixture, [fragment]) == []
        fragment = tree(fixture, 'probe "$UNKNOWN"\n')
        assert [n for _, _, n in gate.scan(fixture, [fragment])] == ['UNKNOWN']
        print('  PASS: clean control and undefined read')
        program = 'printf "%s\\n" "${!TEST_DIR:-fallback}"\n'
        fragment = tree(fixture, program)
        executed = bash(program)
        assert executed.returncode != 0 and 'invalid indirect expansion' in executed.stderr, executed
        result = run_tool(fixture)
        assert result.returncode == 1 and f'{fragment}:1: undefined variable TEST_DIR' in result.stdout, result
        assert '1 reads, 1 undefined' in result.stdout, result
        print('  PASS: guarded indirect expansion reads its base variable')
        fragment = tree(fixture, 'KNOWN=0\nKNOWN=$((KNOWN + TYPO))\n(( KNOWN += OTHERTYPO ))\n')
        assert sorted(n for _, _, n in gate.scan(fixture, [fragment])) == ['OTHERTYPO', 'TYPO']
        print('  PASS: bare names inside $(( )) and (( )) are reads')
        fragment = tree(fixture, 'read VALUE <<<1\nprintf -v OTHER x\nprobe "$VALUE $OTHER"\n')
        assert gate.scan(fixture, [fragment]) == []
        print('  PASS: reached setter branches')
        (fixture / 'tests/defs.sh').write_text('FROM_SOURCE=1\n')
        fragment = tree(fixture, 'source "$TESTS_DIR/defs.sh"\nprobe "$FROM_SOURCE"\n')
        assert gate.scan(fixture, [fragment]) == []
        print('  PASS: reached source branch')
        readme = fixture / 'tests/README.md'
        fragment = tree(fixture, 'probe "$DOCUMENTED"\n')
        readme.write_text(gate.ENV_START + '\n| `DOCUMENTED` | test |\n' + gate.ENV_END + '\n')
        assert gate.scan(fixture, [fragment]) == []
        print('  PASS: documented environment branch')
        readme.write_text(gate.ENV_START + '\n' + gate.ENV_END + '\n')
        for construct in ('read <<<1', 'mapfile <<<1', 'readarray <<<1', 'getopts a opt -a',
                          'source -- "$TESTS_DIR/defs.sh"', 'select x in a; do break; done <<<1',
                          'coproc QZV { :; }', "let 'QZV=1'", 'cat <<EOF\n$QZV\nEOF'):
            tree(fixture, construct + '\n')
            result = run_tool(fixture)
            assert result.returncode == 2 and 'refused unsupported' in result.stderr, (construct, result)
        print('  PASS: unreached constructs refuse with file and line')
        fragment = tree(fixture, 'probe "$TEST_DIR" # GAP_2544\n')
        env = dict(os.environ, SHELL_TOKENS_PLANT_GAP='GAP_2544')
        result = run_tool(fixture, env)
        assert result.returncode == 2 and str(fragment) + ':1:' in result.stderr, result
        print('  PASS: TokenizerGap refuses with file and line')
        mutation.run(ROOT / 'tools/section_undefined_vars.py', base / 'mutants')
        print('  PASS: generated AST mutation oracle')
        planted = base / 'planted.py'
        planted.write_text((ROOT / 'tools/section_undefined_vars.py').read_text() +
                           '\ndef uncovered_branch(value):\n    if value:\n        return 1\n    return 2\n')
        try:
            mutation.run(planted, base / 'planted-mutants')
        except AssertionError as exc:
            assert 'mutation survivors:' in str(exc)
        else:
            raise AssertionError('an uncovered new if branch did not make mutation stage red')
        print('  PASS: uncovered new if branch makes mutation stage red')
    print('section-undefined-vars selftest: 14 passed, 0 failed')
    return 0
