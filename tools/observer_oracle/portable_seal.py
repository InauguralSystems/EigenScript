"""Portable generator for the next sealed set (#2404).

Keep the registered family definitions and random draws byte-for-byte intact.
Run them in a private namespace with a fixed arithmetic policy, including the
formulas evaluated to decide capability and admission to family 15. Scoring
and the historical Round 3 generator still use their original arithmetic.
"""
import ast
from decimal import Context, Decimal, ROUND_HALF_EVEN, localcontext
from functools import lru_cache, reduce
import importlib.util
import math
import operator
from pathlib import Path
from types import SimpleNamespace

import families

# Decimal(int/float) converts the input exactly. ln and exp are correctly
# rounded at the chosen precision. The rule is this fixed computation then
# conversion to binary64, not a claim of correctly rounded transcendental
# functions in binary64. All angles in these families are below 1e6 radians.
TAU = Decimal("6.283185307179586476925286766559005768394338798750211641949889")
PRECISION = 50


@lru_cache(maxsize=4096)
def _ln(x):
    return Decimal(x).ln()


def _power(x, y):
    if isinstance(y, int):
        return x ** y if isinstance(x, int) else float(Decimal(x) ** y)
    return float((_ln(x) * Decimal(y)).exp())


@lru_cache(maxsize=8192)
def _cos(x):
    # Reduce to [-pi, pi] before summing the cosine series. At degree
    # 64 the next term is below 2e-60 throughout that interval.
    angle = x.remainder_near(TAU)
    factor = -angle * angle
    term = result = Decimal(1)
    for n in range(2, 65, 2):
        term = term * factor / (n * (n - 1))
        result += term
    return float(result)


_MATH = SimpleNamespace(pi=math.pi, ceil=math.ceil, log=lambda x: float(_ln(x)),
                        cos=lambda x: _cos(Decimal(x)), sin=lambda x: _cos(TAU / 4 - Decimal(x)))


class _Powers(ast.NodeTransformer):
    """Redirect ** in both Python code and generated expressions. Leave text untouched."""
    def visit_BinOp(self, node):
        self.generic_visit(node)
        if isinstance(node.op, ast.Pow):
            return ast.copy_location(ast.Call(ast.Name('_power', ast.Load()), [node.left, node.right], []), node)
        return node


def _compile(source, filename, mode):
    tree = _Powers().visit(ast.parse(source, filename, mode))
    if mode == 'exec':
        # Rebuild the definitions and dispatch tables, without re-running
        # the module's imports, sys.path change or command-line driver.
        tree.body = [n for n in tree.body if isinstance(n, (ast.FunctionDef, ast.Assign))]
    return compile(ast.fix_missing_locations(tree), filename, mode)


def _formula(g):
    # The same restricted expression environment and arguments as gen.fn.
    args = 'n' if g['kind'] == 'closed' else 'x, n'
    code = _compile(f"lambda {args}: ({g['expr']})", '<sealed formula>', 'eval')
    return eval(code, dict(families.gen.ENV, math=_MATH, _power=_power))


def _private(module):
    spec = importlib.util.spec_from_file_location(module.__name__, module.__file__)
    copy = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(copy)
    return copy


def build(fams, seed):
    """Build a new draw without changing even temporarily what the frozen modules do."""
    gen = _private(families.gen)
    gen.fn = _formula
    derive = _private(families.derive)
    derive.generate = gen.generate
    path = Path(families.__file__)
    # Python 3.12 changed sum(float). Specify the order of the zeta partial sum.
    local = dict(vars(families), gen=gen, derive=derive, math=_MATH, _power=_power,
                 sum=lambda terms: reduce(operator.add, terms, 0))
    with localcontext(Context(prec=PRECISION, rounding=ROUND_HALF_EVEN)):
        exec(_compile(path.read_bytes(), str(path), 'exec'), local)
        corpus = local['build'](fams, seed)
    corpus['note'] = (f"Portable families {sorted(fams)}, seed {seed}; families.py sha256 {families.sha()}; "
                      f"portable_seal.py sha256 {families.sha(__file__)}")
    return corpus
