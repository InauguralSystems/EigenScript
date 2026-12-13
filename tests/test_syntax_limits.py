"""Run the same generated programs through the CLI and the small-stack embedder."""
import resource
from pathlib import Path
import subprocess
import sys
import tempfile

embed = len(sys.argv) == 3 and sys.argv[2] == 'embed'
def small_stack():
    resource.setrlimit(resource.RLIMIT_STACK, (65536, resource.getrlimit(resource.RLIMIT_STACK)[1]))

def check(source, expected=None, diagnostic=None):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / 'shape.eigs'
        path.write_text(source + '\n')
        cmd = [sys.argv[1], 'source', path] if embed else [sys.argv[1], path]
        run = subprocess.run(cmd, capture_output=True, text=True, preexec_fn=small_stack if embed else None)
        if diagnostic:
            assert run.returncode == 1 and diagnostic in run.stderr, run
            assert 'line ' in run.stderr and not run.stdout, run
            if not embed:
                assert run.stderr.count('1 parse error(s)') == 1, run
        else:
            assert run.returncode == 0 and run.stdout.strip() == str(expected), run

for inside in [False, True]:
    d = '    ' if inside else ''
    start = 'define f(x) as:\n' if inside else 'x is 999\n'
    chain = ''.join(d + ('el' if i else '') + f'if x == {i}:\n{d}    print of {i}\n'
                    for i in range(1000))
    check(start + chain + ('f of 999' if inside else ''), 999)
# An inner expression contributes to its enclosing group's depth even
# when the parser has already cached the inner tree.
check('x is ' + '(' * 200 + '1' + (' + 1' * 200 + ')') * 200,
      diagnostic='expression nesting too deep')
check('if false:\n    pass\n' + 'elif false:\n    pass\n' * 1022 +
      'elif true:\n    if true:\n        print of 1', diagnostic='too many elif branches')
for count in [200, 201]:
    check('print of ' + '(' * count + '1' + ')' * count, 1,
          'nesting too deep' if count > 200 else None)
    check('define pair_sum(a,b) as:\n    return a+b\nx is ' +
          '(pair_sum of [1, ' * count + '1' + '])' * count + '\nprint of x',
          count + 1, 'nesting too deep' if count > 200 else None)
for left, right, body, kind in [
        ('[', ']', ','.join(map(str, range(100000))), 'list'),
        ('{', '}', ','.join(f'"k{i}":{i}' for i in range(100000)), 'dict')]:
    check('v is ' + left + body + right + '\nprint of (len of v)', 100000)
    extra = ',1' if kind == 'list' else ',"last":1'
    check('v is ' + left + body + extra + right, diagnostic=kind + ' literal exceeds 100000')
check(''.join('    '*i + 'if true:\n' for i in range(64)) + '    '*64 + 'print of 1',
      diagnostic='indent too deep')
print('PASS: generated syntax boundaries and single limit errors')
