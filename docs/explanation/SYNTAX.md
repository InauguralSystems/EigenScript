# EigenScript Syntax Guide

Use these examples to explore the language. Only [the specification](../reference/SPEC.md) defines it.

## Variables and Assignment

[Specification · variables and assignment](../reference/SPEC.md#variables-and-assignment)

Assignment uses `is`. It is **outward-mutable**: if a variable exists in a
parent scope, assignment updates that binding. If not found, it creates a
new local.

```eigenscript fragment
x is 42
name is "hello"
data is [1, 2, 3, 4, 5]
```

Use `local name is expr` when a binding must be created or updated only in
the current evaluator scope, even if a parent scope already has a name with
the same identifier. It does not create a new block scope for `if` or `loop`;
it binds whichever environment is active for that statement.

```eigenscript
name is "outer"
define example as:
    local name is "inner"
    return name

result is example of null
print of result
print of name               # still "outer"
```
```output
inner
outer
```

### Numeric Semantics

[Specification · numbers and arithmetic](../reference/SPEC.md#numbers-and-arithmetic)

Numbers have exact signed int64 and IEEE-754 float64 kinds. Float overflow
produces infinity, without a `1e308` clamp:

```eigenscript
small_divisor is 1 / 1e-320
large_exp is exp of 999999
print of small_divisor
print of large_exp
```
```output
inf
inf
```

Float division by zero produces signed infinity for a nonzero numerator,
and NaN for a zero numerator. Float or mixed `% 0` produces NaN; float or
mixed `// 0` follows `floor(x / 0)`. Integer `// 0` and `% 0` still raise
`value` (`division by zero` or `modulo by zero`).

`sqrt of -1`, `asin`/`acos` outside `[-1, 1]` and `log1p` below -1 produce
NaN; `log of 0` and `log1p of -1` produce `-inf`. NaN is unequal to itself, including through container
structure. See [Argument guards and arithmetic traps](../reference/SPEC.md#argument-guards-and-arithmetic-traps) for the three `EIGS_STRICT` states. `num of "nan"` and `num of "inf"` still raise `value` in
every mode because they are not numeric-literal text.

### Compound Assignment

[Specification · variables and assignment](../reference/SPEC.md#variables-and-assignment)

All arithmetic, bitwise, and shift operators have compound forms:

```eigenscript fragment x=1 flags=0 val=1
x += 3          # x is x + 3
x -= 1          # x is x - 1
x *= 2          # x is x * 2
flags |= 0x80   # flags is flags | 0x80
flags &= 0x0F   # flags is flags & 0x0F
val <<= 4       # val is val << 4
```

These work on variables, dot-access, and index-access:

```eigenscript fragment obj={"score":0} arr=[1,2] i=0 buf=[0,0]
obj.score += 10
arr[i] *= 2
buf[0] ^= 0xFF
```

Available: `+=`, `-=`, `*=`, `/=`, `%=`, `&=`, `|=`, `^=`, `<<=`, `>>=`

## Functions

[Specification · functions](../reference/SPEC.md#functions)

### Named Parameters (recommended)

[Specification · functions](../reference/SPEC.md#functions)

Define functions with named parameters in parentheses:

```eigenscript
define add(a, b) as:
    return a + b

result is add of [3, 4]
print of result
```
```output
7
```

```eigenscript
define greet(name, age) as:
    return f"Hello {name}, you are {age}"

print of (greet of ["Jon", 30])
```
```output
Hello Jon, you are 30
```

The argument list is unpacked into the named parameters automatically.
(With a named parameter list, `n` is not defined — the implicit `n` exists
*only* when a function has no parameter list.)

### Classic Style

[Specification · functions](../reference/SPEC.md#functions)

Functions can also be defined without named parameters. The argument is `n`:

```eigenscript
define square as:
    return n * n

result is square of 5
print of result
```
```output
25
```

For multiple arguments in classic style, pass a list and unpack manually:
```eigenscript
define add_three as:
    return n[0] + n[1] + n[2]

result is add_three of [10, 20, 30]
print of result
```
```output
60
```

### No arguments

[Specification · functions](../reference/SPEC.md#functions)

Pass `null`:
```eigenscript
define greet as:
    print of "Hello!"

greet of null
```
```output
Hello!
```

## String Interpolation

[Specification · strings](../reference/SPEC.md#strings)

Prefix a string with `f` to enable expression interpolation with `{...}`:

```eigenscript fragment items=[1,2,3]
name is "World"
x is 42
print of f"Hello {name}!"
print of f"x = {x}, doubled = {x * 2}"
print of f"list length: {len of items}"
```

Expressions inside `{}` are evaluated and converted to strings. Use `\{` and
`\}` for literal braces.

Both plain and `f` strings recognize the escapes `\n`, `\t`, `\r`, `\\`, and
`\"`. F-strings additionally recognize `\{` and `\}` for literal braces.
Any other escape is a compile-time error.

## Interactive REPL

[Specification · program model](../reference/SPEC.md#program-model)

Run `eigenscript` with no arguments to enter the REPL:

```
$ eigenscript
EigenScript 0.26.0
Type 'exit' or Ctrl-D to quit.

eigs> x is 42
eigs> print of f"x = {x}"
x = 42
eigs> define double(n) as:
...       return n * 2
...
eigs> double of 21
=> 42
```

Multi-line input (functions, loops, conditionals) is detected automatically
when a line ends with `:`. A dedented `catch`, `elif`, or `else` clause keeps
the compound statement open so its suite can be entered. A blank line ends the
block. So does any other unindented non-blank line — that line is part of the
same unit and runs with the block:

```
eigs> if 2 > 1:
...       total is 51 + 6
... total + 1
=> 58
```

For example, a top-level conditional can be entered as one input unit:

```
eigs> if 1 > 10:
...       print of "big"
... elif 2 > 10:
...       print of "medium"
... else:
...       print of "small"
...
small
```

If such a unit fails to tokenize, parse or compile, nothing in it ran, so the
unindented line that closed it is **re-fed as the start of the next unit**
rather than discarded with the block (#1109). It goes back through the same
rules, so it may open a block of its own:

```
eigs> define f(@) as:
... x is 1
Syntax error line 1: unexpected character '@'
=> 1
eigs> print of x
1
```

The same rules apply to piped (non-tty) input, which is the REPL path the
test suite drives.

## Conditionals

[Specification · conditionals](../reference/SPEC.md#conditionals)

```eigenscript fragment x=1
if x > 0:
    print of "positive"
elif x == 0:
    print of "zero"
else:
    print of "negative"
```

## Loops

[Specification · loops](../reference/SPEC.md#loops)

**While loop:**
```eigenscript fragment counter=0 limit=3
loop while counter < limit:
    counter is counter + 1
```

**For loop** — iterates over a list:
```eigenscript fragment items=[1,2]
for i in range of 10:
    print of i

for item in items:
    print of item
```

## Error Handling

[Specification · error handling](../reference/SPEC.md#error-handling)

```eigenscript
try:
    x is items[100]
catch err:
    print of {"kind": err.kind, "message": err.message, "line": err.line}
```
```output
{"kind": "undefined_name", "message": "undefined variable 'items'", "line": 2}
```

Errors inside a `try` block are caught and bound to the variable after
`catch`: runtime errors bind a dict with `kind`, `message`, `line` and `file`; a `throw`n value
binds **unchanged**, so errors can carry data:

```eigenscript
try:
    throw of {"kind": "validation", "field": "age"}
catch e:
    print of e.kind
```
```output
validation
```

Without a `try` block, an error is fatal: it prints to stderr with a
stack trace (every frame from the failure to the top level) and the
program exits non-zero.

Use `throw` to raise errors from user code:

```eigenscript
define safe_divide(a, b) as:
    if b == 0:
        throw of "division by zero"
    return a / b

try:
    result is safe_divide of [10, 0]
catch err:
    print of f"Error: {err}"
```
```output
Error: division by zero
```

Try/catch blocks can be nested. Errors re-thrown in a catch block are caught
by the outer try.

## Closures

[Specification · closures and lambdas](../reference/SPEC.md#closures-and-lambdas)

Functions capture their defining environment:

```eigenscript
define make_adder(x) as:
    define adder(y) as:
        return x + y
    return adder

add5 is make_adder of 5
print of (add5 of 10)
```
```output
15
```

This works for factory patterns, callbacks, and higher-order programming.

## Operators

[Specification · operator precedence table](../reference/SPEC.md#operator-precedence-table)

**Arithmetic:** `+`, `-`, `*`, `/`, `%`
**Comparison:** `==`, `!=`, `<`, `>`, `<=`, `>=`
**Logical:** `and`, `or`, `not`
**String:** `+` (concatenation when *both* sides are strings)

From tighter to looser, comparisons bind before `not`, which binds before
`and`, then `or`. Arithmetic unary `-` and bitwise unary `~` retain their
tighter unary precedence. Therefore `not 1 < 2` is `not (1 < 2)`; write
`(not 1) < 2` only when the bool/number ordering error is intentional.

### Type rules

[Specification · values and types](../reference/SPEC.md#values-and-types)

- **`+`** adds two numbers or concatenates two strings. It does **not**
  coerce across types — `"n=" + 42` raises. To build text from mixed
  types use an f-string (`f"n={count}"`) or `str of`.
- **Ordering** (`<`, `>`, `<=`, `>=`) requires both operands to be the
  same comparable type (number/number or string/string). Comparing mixed
  types (e.g. `"3" < 4`) raises a runtime error rather than silently
  returning false — catch it with `try`/`catch` if you mean it.
- **Equality** (`==`, `!=`) never coerces. Numbers, strings, and null
  compare by value; lists and dicts compare *structurally* (so
  `[1,2] == [1,2]` is true and `match` works on list/dict patterns);
  functions compare by identity. Operands of different types are simply
  not equal — `"3" == 3` is `false`, never an error — with one exception:
  a `bool` against a number raises (`true == 1`, #1637), because a bool is
  not a number.
- **Bools** (`true`/`false`) are what comparisons, `not` and predicates
  return. Arithmetic on a bool raises; test a bool directly (`if ok:`).

### `of` binds tighter than arithmetic

[Specification · operator precedence table](../reference/SPEC.md#operator-precedence-table)

Function application with `of` binds tighter than `+`/`-`/`*`/`/`. So
`len of xs - 1` means `(len of xs) - 1`, which is usually what you want.
The flip side: `sqrt of x + 1` means `(sqrt of x) + 1`, *not*
`sqrt of (x + 1)`. When the argument is itself an arithmetic expression,
parenthesize it:

```eigenscript fragment x=1 total=1 tax=2
y is sqrt of (x + 1)      # not  sqrt of x + 1
print of (total + tax)    # not  print of total + tax  (would print total, then error)
```

## Lists

[Specification · lists](../reference/SPEC.md#lists)

```eigenscript
items is [1, 2, 3, 4, 5]
print of items[0]
print of (len of items)
append of [items, 6]      # mutates items
```
```output
1
5
```


## Dictionaries

[Specification · dictionaries](../reference/SPEC.md#dictionaries)

Dictionary literals use `{}` with string keys:

```eigenscript fragment
config is {"host": "localhost", "port": 8080, "debug": 1}
```

**Dot access:**
```eigenscript
config is {"host": "localhost", "port": 8080, "debug": 1}
print of config.host
print of config.port
```
```output
localhost
8080
```

Any word can follow the dot, including keywords — `d.loop`, `d.in`,
`d.when` all work: the position after `.` is unambiguous, so
keyword-named keys (e.g. from `json_decode` of external data) are
reachable by dot as well as by bracket.

**Bracket access:**
```eigenscript
config is {"host": "localhost", "port": 8080, "debug": 1}
key is "host"
print of config["host"]
print of config[key]
```
```output
localhost
localhost
```

**Nested dictionaries:**
```eigenscript
app is {"db": {"host": "localhost", "port": 5432}, "name": "myapp"}
print of app.db.host
```
```output
localhost
```

**Builtins:**
```eigenscript
config is {"host": "localhost", "port": 8080, "debug": 1}
print of (keys of config)
print of (values of config)
print of (has_key of [config, "host"])
dict_set of [config, "timeout", 30]      # mutates config
dict_remove of [config, "debug"]         # mutates config
```
```output
["host", "port", "debug"]
["localhost", 8080, 1]
true
```

`has_key` returns the boolean `true` here, not the number `1`. Booleans are
not numbers, so `(has_key of [config, "host"]) == 1` raises a type error.

## eval

[Specification · evaluation model reference](../reference/SPEC.md#evaluation-model-reference)

The `eval` builtin executes a string as EigenScript code and returns the result:

```eigenscript
result is eval of "1 + 2"
print of result
eval of "print of 42"
code is "x is 10\nprint of x"
eval of code
```
```output
3
42
10
```

Evaluated code runs in the caller's current scope. At top level this is the
global scope; inside a function, new names stay in that function's scope.

## Modules (import / load_file)

[Specification · modules](../reference/SPEC.md#modules)

`import name` loads a module into a **namespace** — a dict named
`name` holding the module's top-level definitions. It resolves
`name.eigs` relative to your script first, then `lib/name.eigs` (the standard library), and warns when both exist. Nothing leaks into the global scope; names
starting with `_` stay private to the module.

```eigenscript
import math
print of (math.clamp of [15, 0, 10])
```
```output
10
```

`import shapes` would load *your* `shapes.eigs` next to the script and bind
`shapes.area`; that half of the example is not executed here because the file
belongs to the reader's project, not to this repository.

`load_file` is the non-namespaced form — it executes a file directly
in the current scope:

```eigenscript
load_file of "lib/math.eigs"
print of (abs of -5)
```
```output
5
```

The loaded file's definitions are added to the global environment.

### Path resolution

[Specification · modules](../reference/SPEC.md#modules)

For non-absolute paths, `load_file` and `import` search (in order):

1. The directory of the file containing the call, including nested loaded
   files and functions called later.
2. The [`eigs_modules` walk](../reference/SPEC.md#modules), including a final sibling
   lookup for installed packages.
3. That project root, if present, for project-root-relative paths.
4. `<executable_dir>/../<path>` — relative to the EigenScript binary.
5. `<executable_dir>/../lib/eigenscript/<path>`, then with leading `lib/` stripped.
6. `$HOME/.local/lib/eigenscript/<path>`, then with leading `lib/` stripped.

There is no process cwd search or one-parent fallback. The REPL (including
piped input) and the embed API without a file path use their working directory
as the base. An `eigs.json` at the project root lets a subdirectory file use
project-root-relative paths. The executable-relative steps let external
projects use the source-tree or installed stdlib without copying it. `..` segments
embedded in the `load_file` argument itself are resolved by the OS
normally — there is no sandbox, so a script can read any file the
invoking user can read.

Absolute paths (starting with `/`) are used verbatim with no fallback.

## Interrogatives — Ask Your Code

[Specification · interrogatives asking your code](../reference/SPEC.md#interrogatives-asking-your-code)

Each observed binding in EigenScript tracks its own observer state. Interrogatives are
the query interface. Asking costs nothing extra — the state is maintained as
you go — but that maintenance is paid on every assignment outside
`unobserved:`, whether or not anything asks ([OBSERVER.md](OBSERVER.md#cost)):

| Keyword | Returns | Example |
|---------|---------|---------|
| `what is x` | Current value (scalar), or length (list/string) | `what is loss` → `55.0` |
| `who is x` | Variable name as string | `who is loss` → `"loss"` |
| `when is x` | Observation age (number of assignments) | `when is loss` → `4` |
| `where is x` | Numeric value; non-numeric entropy | `where is loss` → `55.0` |
| `why is x` | Numeric last displacement (null before a step); non-numeric dH | `100.0 → 55.0` gives `-45.0` |
| `how is x` | Numeric `dh_zero / (dh_zero + abs(r))`, null before a step; non-numeric entropy-step settledness | At rest after a step: `1.0` |

```eigenscript
loss is 0.9
loss is 0.5
loss is 0.2

print of (what is loss)
print of (why is loss)     # last numeric displacement
print of (how is loss)
print of (when is loss)
```
```output
0.2
-0.3
0.0016638935108153079
3
```

Numeric `why` tracks raw value displacement, while `how` uses its
relative step `r = Δv / max(abs(v), abs(v_prev), 0.001)`. Int displacements
remain exact when checked int64 subtraction fits. An infinite step gives
`how = 0.0`; NaN or same-sign infinity-to-infinity gives NaN. Non-numeric
bindings retain entropy/dH; see [OBSERVER.md](OBSERVER.md) for the full case
table and fixed points.

Use interrogatives for debugging, convergence detection, or understanding
runtime behavior without writing logging code.

### Temporal Interrogatives — Ask About the Past

[Specification · temporal interrogatives](../reference/SPEC.md#temporal-interrogatives)

Two forms reach backward through a variable's assignment history.
Both work on top-level (global) bindings, are always on — no
environment variable or debug build required — and return `null`
on a miss rather than erroring.

**`prev of x`** — the value `x` held immediately before its most
recent assignment:

```eigenscript
loss is 100.0
loss is 80.0
print of (prev of loss)
```
```output
100.0
```

Returns `null` when `x` has been assigned fewer than two times. Note
the connector: `prev` uses `of` (like a function call), while the six
observer interrogatives use `is`.

**`at <expr>` qualifier** — any value-returning interrogative can be
pinned to a source line. The operand is a full expression evaluated at
query time; the answer is the last value bound at or before that line:

```eigenscript
x is 1        # line 1
x is 2        # line 2
x is 3        # line 3

print of (what is x at 2)
print of (prev of x at 3)    # value before the assign at/before line 3
print of (when is x at 2)    # assignment count up to line 2
print of (who is x at 2)
print of (where is x at 2)   # numeric value as of the line-2 assign
print of (why is x at 2)     # exact displacement as of the line-2 assign
```
```output
2
2
2
x
2
1
```

**A line inside a loop is asked once, not per iteration.** "The last value
bound at or before that line" is a statement about the *run*, so a line the
loop executed four times answers with the fourth assignment — the final one,
not the first (#736). This is where the rule stops matching intuition:

```eigenscript
total is 0
for i in range of 4:
    total is total + i     # line 3, runs four times
print of (what is total at 3)
print of (when is total at 3)
```
```output
6
5
```

To pin a single iteration, record it yourself (`snapshots[i] is total`);
`at` addresses source lines, and a loop body's line has one history, not one
per pass.

All seven temporal forms support `at`. The observer-derived three
(`where`/`why`/`how`) answer from per-assign observer snapshots that
are captured only when the compiled program actually contains such a
query — programs that never ask pay nothing. Queries before the first
assignment to the name return `null`.

**`state_at of line`** — the whole-program version: returns a dict
mapping every tracked binding to the value it held at or before `line`
(names not yet assigned by then are omitted). See
[BUILTINS.md](../reference/BUILTINS.md). Names of the form `__name__` are reserved for
the runtime and are refused in every binding position with parse error
`E006`. The observed-loop machinery itself binds `__loop_exit__` and
`__loop_iterations__`; reads of those runtime names remain legal. The whole
form is filtered out of `state_at` and of `--step`'s bindings listing (#736,
#1908).

`prev`, and `at` inside an interrogative, are soft keywords — outside
these positions they parse as ordinary identifiers, so existing code
using them as variable names keeps working.

For recording full execution traces and replaying nondeterministic
runs deterministically, see [TRACE.md](../reference/TRACE.md).

## Observer Semantics

[Specification · observer semantics and predicates](../reference/SPEC.md#observer-semantics-and-predicates)

The observer system classifies value trajectories automatically:

```eigenscript
loss is 1.0
status is report of loss
state is observe of loss
print of state
```
```output
["equilibrium", 1.0, null, null]
```

With the fragment's single initial `loss` assignment, `status` is
`"equilibrium"`; `why` and previous `why` are null because no step
exists. An `improving` verdict requires a significant lower running best.
Numeric trajectory snapshots carry `rel/raw/exact/best/since/last_value`,
with empty `dh` and null entropy fields; an explicit entropy classification
on a numeric snapshot raises `value`. At a current NaN all predicates are
false and report is `undefined`. See [PREDICATES.md](../reference/PREDICATES.md) for
the convergence and stability bands, D2 improvement and the non-finite rules.

Six trajectory states: `improving`, `diverging`, `stable`, `equilibrium`,
`oscillating`, `converged`.

**Predicates** — boolean keywords for use in conditions:
```eigenscript fragment loss=1.0 lr=0.1
loop while not converged:
    loss is loss * 0.9
    if stable:
        print of "reached stable band"
    if oscillating:
        lr is lr * 0.5   # reduce learning rate
```

The observer tracks every variable. Predicates check the most recently
observed value. `report of x` and `observe of x` let you query any
specific variable.

## Unobserved Blocks — Opting Out

[Specification · observer semantics and predicates](../reference/SPEC.md#observer-semantics-and-predicates)

The observer runs on every assignment so interrogations are always
cheap. That cost is unavoidable when the value *might* be observed
later — and wasted when you know a region won't be.

The `unobserved` block is the user-level opt-out:

```eigenscript fragment game={"px":0,"py":0,"vx":1,"vy":1,"angle":0} DT=0.016
unobserved:
    game.px is game.px + game.vx * DT
    game.py is game.py + game.vy * DT
    game.angle is game.angle + DT
```

Inside the block:

- **Numeric mutations land in place.** Local-var and dict-field
  assignments whose right-hand side is pure arithmetic over numbers
  update the existing `Value`'s data, keeping pointer identity. No
  intermediate allocation.
- **Entropy tracking is skipped.** Entropy / dH / obs_age on touched
  values stay frozen at whatever the last observed write left them; a numeric assignment to a name still updates that name's value trajectory, so its `when`, `where`, `why` and `how` stay current.
- **Observer predicates raise.** A predicate asked inside the block, or in a function called from it, raises `value` (#871).

Outside the block, normal observed behavior resumes. Nested `unobserved`
blocks compose — the inner block doesn't re-enable observation.

This mirrors the save-restore pointer pattern in `numerical_grad_*`
(identity-preserving raw swap), at statement scope and visible in user source.

**When to reach for it:** game loops, physics integrators, and other
hot paths where you'll inspect state via normal reads (`game.px`),
not via interrogatives (`what is game.px`).

## Standard Library

[Specification · modules](../reference/SPEC.md#modules)

Libraries live in `lib/` and are loaded with `load_file`:

| Module | Functions |
|--------|-----------|
| `lib/math.eigs` | `math_abs`, `max_val`, `min_val`, `clamp`, `lerp`, `math_dot` |
| `lib/list.eigs` | `map`, `filter`, `reduce`, `reverse`, `zip`, `flatten` |
| `lib/string.eigs` | `string_join`, `repeat`, `pad_left` |
| `lib/sanitize.eigs` | `sanitize_text`, `is_garble`, `clean_response` |
| `lib/auth.eigs` | `auth_login`, `auth_check`, `auth_logout` |

See [BUILTINS.md](../reference/BUILTINS.md) for the complete builtin reference.

## Gotchas

[Specification · argument unpacking](../reference/SPEC.md#argument-unpacking)

**The one-element spread trap:** `f of [x]` (a one-element list) passes `x`, not the list — write `f of ([x])` to pass the list whole. For a single argument to a
multi-parameter (or defaulted) function, write `f of (x)`; `f of ([a, b])` passes
a literal list whole. (`f of x` for a bare value is fine.)

**Strings are bytes, not characters.** `len`/`char_at`/indexing operate on bytes;
a multibyte character has length > 1. Use `lib/utf8.eigs` for codepoint
semantics. See [SPEC.md → Text and Unicode](../reference/SPEC.md).

**Floats follow IEEE 754.** NaN and infinities are values by default;
`EIGS_STRICT=1` traps non-finite arithmetic results (see *Numeric Semantics*
above). Ints are exact throughout int64; float integer exactness ends at
2^53. Integer bitwise ops act on int64.
