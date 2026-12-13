"""#2444: separate IEEE transport, arithmetic and checked conversions."""
from itertools import product
from pathlib import Path
import sys
import tempfile

from nonfinite_math import NF, Runner, STATES, TIERS, expr, reference


def transport():
    # Every store starts with a fresh, different cell. Inspect raw storage
    # before using ordinary reads, which intentionally canonicalize NaNs.
    stores = ['b[0] is v', 'b[0.0] is v', 'buf_set of [b, 0, v]',
              'set_at of [b, 0, v]', 'buf_fill of [b, 0, 1, v]',
              'b is buf_from_list of ([v])', 'copy_into of [b, 0, [v]]',
              'copy_into of [b, 0, src]', 'buf_copy of [src, 0, b, 0, 1]',
              'b is src[0:1]']
    lines = ['src is buf_from_list of ([v])']
    for store in stores:
        lines += ['b is buffer of 1', store, 'print of (buf_get_bits of [b, 0])']
    lines += ['m is buffer of [1, 1]', 'set_at of [m, 0, 0, v]',
              'print of (buf_get_bits of [m, 0])',
              'print of (buf_get_bits of [src, 0])',
              'for item in b:', '    print of (f64_bits of item)']
    reads = ['b[0]', 'buf_get of [b, 0]', 'get_at of [b, 0]',
             'get_at of [m, 0, 0]', 'gather of [b, 0]', '(gather of [m, [0]])[0]']
    lines += [f'print of (f64_bits of ({read}))' for read in reads]
    for store in ['tensor_save of [b, path]', 'tensor_save of [[v], path]',
                  'stream_open of [path, 1]\nstream_write of v\nstream_close of null']:
        lines += [store, 'loaded is tensor_load of path', 'print of (f64_bits of loaded[0])']
    lines += ['print of [b == b, b == src, b[0] > 1]']
    return lines, len(stores) + len(reads) + 6


def arithmetic(value, answers):
    cases = {'sum': 'b', 'mean': 'b', 'norm': 'b', 'dot': '[b, b]',
             'buf_dot': '[b, b, 0, 0, 2]', 'buf_peak': '[b, 0, 2]'}
    for name, args in cases.items():
        yield f'{name} of {args}', answers[name, value]
    for name in ('add', 'subtract', 'multiply', 'divide', 'pow'):
        for other in ('2.0', '[2.0, 2.0]'):
            yield f'({name} of [b, {other}])[0]', answers[name, value]
    for op, answer in [('/ b[1]', value), ('% 3', 'nan'), ('* 0.5', value), ('+ 0', value)]:
        yield 'b[0] ' + op, answer


def updates(value):
    for call in ['buf_mix of [d, vals, 0, 0, 2, 1]',
                 'scatter_add of [d, [0, 1], vals]',
                 'scatter_add of [d, [0, 1], [1, v]]']:
        yield 'd is buf_from_list of [1, 2]', call, '[1.0, 2.0]', '[2.0, ' + value + ']'
    yield 'd is buf_from_list of [1, v]', 'buf_scale_range of [d, 0, 2, 2]', \
        '[1.0, ' + value + ']', '[2.0, ' + value + ']'


def check(runner, tier, state, value, answers):
    strict = state == '1'
    lines, n = transport()
    src = ['import math', 'v is ' + expr(value), 'path is "@SCRATCH@/data"'] + lines
    eq = 'false' if value == 'nan' else 'true'
    wanted = [NF[value]]*n + [f'[{eq}, {eq}, ' + ('true]' if value == 'inf' else 'false]')]
    src += ['b is buf_from_list of [v, 2.0]']
    for call, answer in arithmetic(value, answers):
        src += ['try:', '    print of (' + call + ')', 'catch e:', '    print of e.kind']
        wanted.append('value' if strict else answer)
    src += ['vals is buf_from_list of [1, v]']
    for setup, call, before, after in updates(value):
        src += [setup, 'try:', '    ' + call, '    print of "ok"', 'catch e:',
                '    print of e.kind', 'print of [d[0], d[1]]']
        wanted += ['value', before] if strict else ['ok', after]
    src += ['calls is [0]', 'define loss(x) as:', '    calls[0] += 1', '    return 1.0']
    for suffix in ('', '_rows', '_cols'):
        for setup, index in [('[[1.0, v]]', '[0][1]'), ('reshape of [vals, 1, 2]', '[1]')]:
            indices = {'': '', '_rows': ', [0]', '_cols': ', [1]'}[suffix]
            src += ['calls[0] is 0', 'p is ' + setup, 'try:',
                    f'    g is numerical_grad{suffix} of [loss, p{indices}, 0.01]',
                    '    print of g' + index, 'catch e:', '    print of e.kind',
                    'print of p' + index, 'print of calls[0]']
            # The finite prefix contributes two calls unless only column 1
            # was selected. A strict trap skips both calls for the last cell.
            prefix_calls = 0 if suffix == '_cols' else 2
            wanted += ['value' if strict else '0.0', value,
                       str(prefix_calls + (0 if strict else 2))]
    if not strict:
        for fn, power in [('log2', 8), ('log10', 1000)]:
            src += [f'logs is math.{fn} of (buf_from_list of [0, -1, {power}])',
                    'print of [logs[0], logs[1], logs[2]]']
            wanted.append('[-inf, nan, 3.0]')
    src += ['a is buf_from_list of [1, 2]', 'scatter_add of [a, [1, 0], a]',
            'print of [a[0], a[1]]']
    wanted.append('[4.0, 3.0]')
    ok, actual, _ = runner.run('\n'.join(src)+'\n', state, tier)
    if not ok or actual.splitlines() != wanted:
        for i, (got, want) in enumerate(zip(actual.splitlines(), wanted)):
            if got != want:
                raise ValueError((tier, state, value, i, got, want, actual[-300:]))
        raise ValueError((tier, state, value, len(wanted), actual))
    return len(wanted)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as directory:
        runner = Runner(sys.argv[1], Path(directory))
        rows = list(product('sum mean norm dot buf_dot buf_peak add subtract multiply divide pow'.split(), NF))
        results = reference(runner.scratch, [(name, [v, '2.0']) for name, v in rows])
        answers = {key: result[0] for key, result in zip(rows, results)}
        count = sum(check(runner, tier, state, v, answers)
                    for tier, state, v in product(TIERS, STATES, NF))
        print(f'PASS: nonfinite buffer contracts ({count} answers)')
