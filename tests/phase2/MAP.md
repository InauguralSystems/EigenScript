# tests/phase2/MAP.md: #1758 items to the test rows that pin them

This is the skeleton, committed in round 0 with `docs/design/phase2-numbers.md`
and revised in design round 2 (row shapes, tier witnesses, the leaf
differential, the record-twice tape rows).
Round 1 writes each row as `tests/phase2/rows/<id>.eigs` (or `<id>.sh` for a
row that needs a shell: tape, env, files), with its exact expected stdout in
`<id>.out`.

`tools/phase2_check.sh <tag-binary> <branch-binary>` (design: §9.2 of the
design doc) runs every row:
- against the **v0.46.0 tag** (`4a3a5c19`, built from the tag commit, not
  main) and the branch;
- in four tiers: `EIGS_JIT_OFF=1`, the default JIT,
  `EIGS_JIT_OSR_THRESHOLD=1`, and `trace` (`EIGS_TRACE=<scratch>/t.tape`,
  default JIT). The leaf evaluator is off under trace, so the `trace` tier is
  the leaf differential: a row must print the same in it as in the others.

Every change row must FAIL on the tag and PASS on the branch in every tier,
and its witness must hold on the branch (design §9.1), or it is VACUOUS.
`phase2_check.sh --through <commit>` checks only the rows whose `[Rn]` has
landed by that commit (a row tagged `[Ra/Rb]` lands with the later); R1.1,
R1.2 and R2.1 have no rows of their own and are checked by their mechanical
gates (design §9.2).

## Format (machine-read by `phase2_check.sh`)

- `### <ITEM>` opens an item. The items are fixed by #1758 Revision 1: `N1`
  to `N14`, `N4b`, `A`, `B`, `T1`, `O1` to `O4`. Every item must have at
  least one row.
- ``- `<row-id>` [Rn] <program sketch>`` is one row. Below it, two more
  lines: `-> <branch stdout>`, and `tag: <behaviour>`.
  A row whose program pins several items lists them in its file header
  (`# ITEMS: O3 T1`); it appears here once, under its first item.
  - The row id is the file stem. Every id must have a file, and every file
    must be listed here.
  - `[Rn]` is the commit of the round plan that makes the row pass on the
    branch.
- In program sketches, ` / ` separates source lines and `{try X catch}` means:
  ```
  try:
      X
  catch e:
      print of [e.kind, ...]
  ```
  The row file holds the exact program.
- `tag:` says why the row fails on v0.46.0:
  - `(probed main)` is output observed on the main-checkout binary (0.46.0,
    built 2026-10-13). Main differs from the tag only by #1740/#1741
    (bitwise and range conversion) and #1735.
  - `(read)` is derived from the tag's source.
- **Invariants** (`[Rn, invariant]`, R1.7-D3) already pass on the pre-round base. They run on every declared branch tier and are counted separately from change rows; the v0.46 anchor predates their landed contract. Pre-registration records base-green evidence.
- **Controls** (`ctl.*`) must PASS on both binaries. They guard behaviour
  the branch must preserve, and are counted separately: never in
  `tag_fail`.
- **Gates** (`gate.*`) name a check the Done-when runs on its own (the
  observer oracle with `--floor`, the db parameter test). `phase2_check.sh`
  lists them and verifies their command exists, but does not run or count
  them as rows.
- **Shape and witness.** A row without a `shape:` line is shape `S`
  (straight-line module code, interpreted in every tier, witness `none`).
  The other shapes carry a fourth line, `shape: <L|F|O>  witness: <kind>
  <chunk>... [<OP>]  ops: <OP>...`:
  - `L`: a one-line helper (the leaf evaluator); `F`: a multi-statement
    function called at least 60 times (the function JIT), whose witnessed
    call is its LAST call (`EIGS_JIT_HOT` records the last run); `O`: a
    `loop while true:` loop, in a function or at module level, witnessed in
    the `osr` tier, whose only exit is a `return` right after the claimed ops
    (at module level, `print of <r>` first).
  - witness kinds (design §9.1): `leaf <fn>` (no `EIGS_JIT_HOT` entries for
    `<fn>` in the normal run, K >= 1 in the `trace` run), `leaf-gen <fn>`
    (the same K >= 1 entries in both: every call took the generic path),
    `fn <fn>` (`jit yes`, `adv RET`), `fn-stop <fn> <OP>` (`jit yes`, the
    op at `adv` is `<OP>`), `osr <chunk>` (`osr yes` and `oadv == len`: the
    last OSR entry reached the return sentinel, so it ran the body natively),
    `osr-stop <chunk> <OP>` (`oadv != len`, and the op at `oent + oadv` is
    `<OP>`). Each kind was calibrated on main against a plant where the
    claimed op did not run as claimed (design §9.1).
  - `leaf` and `leaf-gen` may name several helpers; each must hold.
  - `ops:` lists the opcodes whose JIT or leaf arm the row exercises: run
    natively, or stopped at exactly (a `-stop` witness's `<OP>`, which proves
    the guard or the scanner's refusal of that op). Ops after a stop are not
    listed. `phase2_check.sh` requires the union over all `L`/`F`/`O` rows to
    cover every JIT-emitter and leaf-evaluator arm that holds a numeric site (the
    inventory file's `## Numeric arms` lists them: 15 emitter arms and 5 leaf
    arms today).
  - The witnesses state round 1's expectation. The JIT and the leaf bail on
    an int that meets an arithmetic, comparison, bitwise or index op, or on
    an int literal, until round 5, so such a row's witness is a `-stop` or
    `leaf-gen`: the guard fired and the interpreter produced the output. An
    int that only moves (into a local, a field, a list element or a module
    binding) passes through the JIT's C helpers and the leaf's borrows, so
    those rows' witnesses are native, as are the float rows'.
    `(witness probed main)` marks a witness observed on the main binary
    (with a double where the row passes an int); the others are read from
    design §2.7, §4.1 and §4.5.

---

### N1
- `N1.negative-past-int64-is-float` [R1.7, invariant] R1.7-D1: `-9223372036854775809` is a float equal to INT64_MIN; N6 prints Python repr
  -> `[true, "float"]`, then `-9.223372036854776e+18`
  tag: num_type undefined; R1.7-D3 prints the literal separately; observed base already prints the N6 text (15..17 round-trip writer), so the entire row is an invariant under D3.
- `N1.leaf-float-kind` [R1.3] leaf helpers return 1.0, 0.0 and 0.5; `num_type` checks their kinds before N6 changes their display
  -> `["float", "float", "float"]`
  tag: `num_type` undefined.
  shape: L  witness: leaf onef zerof halff  ops: NUM_ONE NUM_ZERO CONST
- `N1.fn-float-kind` [R1.3] a hot function computes `a * 1.0 + 0.0`, then checks the result's kind
  -> `["float", true]`
  tag: `num_type` undefined.
  shape: F  witness: fn f  ops: NUM_ONE NUM_ZERO MUL ADD
- `N1.literal-kind` [R1.3] `print of [num_type of 3, num_type of 3.0, num_type of 1e3, num_type of 0x10]`
  -> `["int", "float", "float", "int"]`
  tag: `num_type` is undefined, an error (read)
- `N1.exact-past-2p53` [R1.3] `print of [9007199254740993, 9223372036854775807]`
  -> `[9007199254740993, 9223372036854775807]`
  tag: `[9007199254740992, 9.223372036854776e+18]` (probed main)
- `N1.decimal-past-int64-is-float` [R1.3] `x is 9223372036854775808 / print of [num_type of x, x]`
  -> `["float", 9.223372036854776e+18]`
  tag: `num_type` undefined (read)
- `N1.hex-range` [R1.3] #2692: print hex literals at 2^63−1, 2^63, 2^64−1 and a zero-padded 1, then `try_parse` at 2^64−1 and on three overflowing literals
  -> `[9223372036854775807, -9223372036854775808, -1, 1]`, `[true, false, false, false]`
  tag: `[9.223372036854776e+18, 9.223372036854776e+18, 1.8446744073709552e+19, 1]`, `[true, true, true, true]` (probed v0.46.0)
- `N1.canon-eq` [R1.3] `a is abs of -5 / b is 0 - 5 / print of [a == 5, -b == 5, num_type of a]`
  -> `[true, true, "int"]`
  tag: `num_type` undefined. (Round 0 named this row as plant 1's check; it cannot see that plant, because everything compares by value (design §2.1). Plant 1's check is `tests/phase2/slot_layer.c`.)
- `N1.leaf-int-literal` [R1.3] `define big(x) as: return 9007199254740993 / define one(x) as: return 1 / print of [big of 0, one of 0]`
  -> `[9007199254740993, 1]`
  tag: `[9007199254740992, 1]` (probed main, all three tiers)
  shape: L  witness: leaf-gen big one (the leaf scanner refuses `OP_INT_CONST` and `OP_INT_ONE`)  ops: INT_CONST INT_ONE
- `N1.leaf-float-literal` [R1.7] `define onef(x) as: return 1.0 / define zerof(x) as: return 0.0 / define halff(x) as: return 0.5 / print of [onef of 7, zerof of 7, halff of 7]`
  -> `[1.0, 0.0, 0.5]` (the leaf's `NUM_ONE`, `NUM_ZERO` and `CONST` keep their float meaning)
  tag: `[1, 0, 0.5]` (probed main)
  shape: L  witness: leaf onef zerof halff (witness probed main: no entries normally, 1 each under trace)  ops: NUM_ONE NUM_ZERO CONST
- `N1.leaf-dot-get` [R1.3] `define px(p) as: return p.x / d is {"x": 9007199254740993} / print of (px of d)`
  -> `9007199254740993` (an int field is borrowed through the leaf with no arithmetic, so the leaf computes it even in round 1)
  tag: `9007199254740992` (probed main)
  shape: L  witness: leaf px (witness probed main: no entries normally, 1 under trace)  ops: LOCAL_DOT_GET
- `N1.fn-float-literals` [R1.7] `define f(a) as: t is a * 1.0 / u is t + 0.0 / return u`, called 60 times with `2.0`; print the last result
  -> `2.0` (the JIT's `NUM_ONE`/`NUM_ZERO` emitters keep their float meaning)
  tag: `2` (probed main)
  shape: F  witness: fn f (witness probed main: `f 60 yes ... RET`)  ops: NUM_ONE NUM_ZERO MUL ADD
- `N1.fn-int-literal` [R1.3] `define g(a) as: warm is 0.5 / t is a + 1 / return t * 2`, called 60 times with `9007199254740992`; print the last result
  -> `18014398509481986`
  tag: `18014398509481984` (probed main)
  shape: F  witness: fn-stop g INT_ONE (the JIT scanner refuses the new opcode)  ops: INT_ONE
- `N1.fn-dot-fields` [R1.3] `define setx(p, q) as: p.x is q / return p.x`, called 60 times with `[{"x": 1}, 9007199254740993]` (a fresh dict each time); print the last result
  -> `9007199254740993` (the field store and load take their C helpers for a non-double and the thunk runs on)
  tag: `9007199254740992` (probed main)
  shape: F  witness: fn setx (witness probed main, with a double: `setx 60 yes ... RET`)  ops: LOCAL_DOT_SET LOCAL_DOT_GET
- `ctl.N1.fn-int-truthiness` (control) `define truth(a) as: if a: return 1 / return 2`, called 60 times with `0`; `print of [truth of 0.0, truth of 5, truth of 0]` (the int call is LAST, so `EIGS_JIT_HOT` records it)
  -> `[2, 1, 2]` on both (0 and 0.0 are falsy)
  shape: F  witness: fn-stop truth JUMP_IF_FALSE (an SMI condition fails the bool and number checks)  ops: JUMP_IF_FALSE
- `ctl.N1.fn-int-not` (control) `define neg(a) as: r is not a / return r`, called 60 times with `0`; `print of [neg of 0.0, neg of 5, neg of 0]` (the int call is LAST)
  -> `[true, false, true]` on both
  shape: F  witness: fn-stop neg NOT (an SMI fails NOT's number check)  ops: NOT
- `N1.fn-int-local` [R1.3] `define keep(q) as: t is q / return t`, called 60 times with `9007199254740993`; print the last result
  -> `9007199254740993` (an int stored into a local takes `SET_LOCAL`'s generic swap and the thunk runs on)
  tag: `9007199254740992` (probed main)
  shape: F  witness: fn keep (witness probed main, with a double: `keep 60 yes ... RET`)  ops: SET_LOCAL POP
- `N1.osr-global-int-store` [R1.3] `x is 0 / define put(big, n) as: i is 0.0 / loop while true: (x is big / i is i + 1.0 / if i >= n: return x)`; `print of (put of [9007199254740993, 4.0])` (`x is big` inside `put` writes the module binding: `SET_NAME`)
  -> `9007199254740993`
  tag: `9007199254740992` (probed main)
  shape: O  witness: osr put (the boxed int moves through `SET_NAME` without a guard; witness probed main with a double: `oadv 106` = `len 106`)  ops: SET_NAME NUM_ONE ADD GE JUMP_IF_FALSE
- `N1.osr-int-counter` [R1.3] `define count(n) as: i is 9007199254740990 / k is 0.0 / loop while true: (i is i + 1 / k is k + 1.0 / if k >= n: return i)`; `print of (count of 10.0)`
  -> `9007199254741000`
  tag: `9007199254740992`: the double counter stalls at 2^53 (probed main)
  shape: O  witness: osr-stop count INT_ONE (the OSR scanner stops at the literal `1`, the body's first int op)  ops: INT_ONE

### N2
- `N2.sort-by-exact` [R1.3] numeric key callbacks return both int and float keys around 2^53, with a stable equal-key pair
  -> `["low", "tie-a", "tie-b", "high"]`
  tag: the high int rounds to the low float, so the input order survives.
- `N2.int-eq-float-kinds` [R1.3] `print of [1 == 1.0, 1 != 1.0, num_type of 1, num_type of 1.0]`
  -> `[true, false, "int", "float"]`
  tag: `num_type` undefined (read)
- `N2.exact-eq-past-2p53` [R1.3] `print of [9007199254740993 == 9007199254740992.0, 9007199254740993 != 9007199254740992.0]`
  -> `[false, true]`
  tag: `[true, false]` (probed main: the lexer rounds)
- `N2.exact-order` [R1.3] `print of [9007199254740993 > 9007199254740992.0, 9223372036854775807 < 9223372036854775808.0]`
  -> `[true, true]`
  tag: `[false, false]` (probed main for the second)
- `N2.membership-exact` [R1.3] `print of [list_contains of [[9007199254740993], 9007199254740992.0], list_index_of of [[1, 9007199254740993], 9007199254740992.0]]`
  -> `[false, -1]`
  tag: `[true, 1]` (read: everything is a double)
- `N2.sort-exact` [R1.3] `print of (sort of [9007199254740993, 9007199254740992, -1])`
  -> `[-1, 9007199254740992, 9007199254740993]`
  tag: the literal rounds, so `[-1, 9007199254740992, 9007199254740992]` (probed main, same shape)
  round: R1.2 wrote the exact int comparator; the first int literals make it live in R1.3.
  R2.2 / RULING R22-1: exact nonzero mixed comparisons remain unchanged;
  ordering puts `-0.0` before the equivalent stable class `{int 0, +0.0}`.
  Equality still equates every zero. The ordinary `[0fv]` regression
  `tests/test_ieee_order_1758.eigs` covers `[0.0, 0, -0.0]` and all its
  permutations in interpreter, default JIT and OSR modes.
- `N2.fn-exact-compare` [R1.3] `define lt(a, b) as: t is a < b / return t`, called 60 times with `[9007199254740992, 9007199254740993]`; print the last result
  -> `true`
  tag: `false` (probed main)
  shape: F  witness: fn-stop lt LT (a boxed int fails the operand guard)  ops: LT
- `N2.fn-compare-all` [R1.3] `define cmp(a, b) as: e is a == b / n is a != b / g is a > b / l is a <= b / q is a >= b / return [e, n, g, l, q]`, called 60 times with `[9007199254740993, 9007199254740992.0]`; print the last result
  -> `[false, true, true, false, true]` (N2's exact cross-kind compare)
  tag: `[true, false, false, true, true]` (probed main)
  shape: F  witness: fn-stop cmp EQ (a boxed int fails the first comparison's guard)  ops: EQ
- `ctl.N2.fn-float-compare` (control) `define ltf(a, b) as: t is a < ( / b) / return t`, called 60 times with `[0.5, 0.75]`; the written comparison spans physical lines (#1425)
  -> `true` on both
  shape: F  witness: fn ltf (the native full return must cross both operator-line markers)  ops: BINARY_LINE LT BINARY_LINE_END
- `ctl.N2.float-eq` (control) `print of [0.5 + 0.25 == 0.75, 1 == 1.0, 3 < 3.5]`
  -> `[true, true, true]`, both binaries

### N3
- `N3.int-ops-kind` [R1.3] `print of [num_type of (2 + 3), num_type of (7 - 9), num_type of (6 * 7), num_type of (2 + 0.5)]`
  -> `["int", "int", "int", "float"]`
  tag: `num_type` undefined
- `N3.exact-product` [R1.3] `print of [3037000499 * 3037000499, 4503599627370496 * 2 + 1]`
  -> `[9223372030926249001, 9007199254740993]`
  tag: `[9.223372030926249e+18, 9007199254740992]` (probed main)
- `ctl.N3.small-ints` (control) `print of [1 + 2, 10 - 3, 6 * 7, -4]`
  -> `[3, 7, 42, -4]`, both binaries
- `N3.leaf-mul-exact` [R1.3] `define sq(x) as: return x * x / print of (sq of 94906267)`
  -> `9007199515875289`
  tag: `9007199515875288` (probed main; the critic's gdb probe shows the leaf computed it there)
  shape: L  witness: leaf-gen sq (an SMI operand makes the leaf's MUL bail)  ops: MUL
- `N3.leaf-add-exact` [R1.3] `define add2(a, b) as: return a + b / print of (add2 of [9007199254740992, 1])`
  -> `9007199254740993`
  tag: `9007199254740992` (probed main)
  shape: L  witness: leaf-gen add2  ops: ADD
- `ctl.N3.leaf-float` (control) `define sqf(x) as: return x * x / print of (sqf of 1.5)`
  -> `2.25` on both
  shape: L  witness: leaf sqf (witness probed main: no entries normally, 1 under trace)  ops: MUL
- `N3.fn-arith-exact` [R1.3] `define f(a, b) as: t is a * ( / b) / u is t + a / return u - b`, called 60 times with `[94906267, 94906267]`; print the last result; the operator-line stamp precedes the int guard fallback
  -> `9007199515875289`
  tag: `9007199515875288` (probed main)
  shape: F  witness: fn-stop f MUL  ops: BINARY_LINE MUL
- `N3.osr-sum-exact` [R1.3] `define total(n, step) as: acc is 9007199254740000 / i is 0.0 / loop while true: (acc is acc + step / i is i + 1.0 / if i >= n: return acc)`; `print of (total of [1000.0, 1])`
  -> `9007199254741000`
  tag: `9007199254740992`: the double sum stalls at 2^53 (probed main)
  shape: O  witness: osr-stop total ADD (a boxed int and an SMI fail ADD's operand guard)  ops: ADD
- `N3.osr-module-sum` [R1.3] module-level `acc is 9007199254740000 / step is 1 / i is 0.0 / loop while true: (acc is acc + step / i is i + 1.0 / if i >= 1000.0: (print of acc / return acc))`
  -> `9007199254741000`
  tag: `9007199254740992` (probed main)
  shape: O  witness: osr-stop <module> ADD (module-level OSR; a boxed int fails ADD's operand guard)  ops: ADD
- `ctl.N3.osr-float` (control) `define totalf(n) as: acc is 0.5 / i is 0.0 / loop while true: (acc is acc + ( / 1.5) / i is i + 1.0 / if i >= n: return acc)`; `print of (totalf of 100.0)`; the addition spans physical lines (#1425)
  -> `150.5` on both
  shape: O  witness: osr totalf (the sole in-body return must follow both operator-line markers)  ops: BINARY_LINE ADD BINARY_LINE_END CONST NUM_ONE GE JUMP_IF_FALSE SET_LOCAL POP

### A
- `A.add-overflow-raises` [R1.3] `{try print of (9223372036854775807 + 1) catch}`, printing `[e.kind, (index_of of [e.message, "+"]) >= 0]`
  -> `["value", true]`
  tag: prints a rounded double, no raise (read). **Plant 4's named check is the
  `overflow_add` assertion in `tests/phase2/slot_layer.c`; this row is its MAP
  semantic counterpart.**
- `A.sub-overflow-raises` [R1.3] `{try print of (-9223372036854775807 - 2) catch}`, the same print with `"-"`
  -> `["value", true]`
  tag: a double, no raise
- `A.mul-overflow-raises` [R1.3] `{try print of (4611686018427387904 * 2) catch}`, the same print with `"*"`
  -> `["value", true]`
  tag: `9.223372036854776e+18`, no raise
- `A.sum-overflow-raises` [R1.6b] `{try print of (sum of [9223372036854775807, 1]) catch}`
  -> `["value", true]`, the message naming `sum`
  tag: a double sum, no raise
- `A.tensor-scalar-overflow-raises` [R1.6b] `{try print of (multiply of [4611686018427387904, 2]) catch}`
  -> `["value", true]`, the message naming `multiply`
  tag: a double
- `A.leaf-mul-overflow` [R1.3] `define sq(x) as: return x * x / {try print of (sq of 3037000500) catch}`, printing `e.kind`
  -> `value` (the leaf bails; the generic path raises with the caller's line)
  tag: `9.22337203700025e+18`, no raise (probed main)
  shape: L  witness: leaf-gen sq  ops: MUL
- `A.fn-add-overflow` [R1.3] `define inc(a) as: warm is 0.5 / t is a + 1 / return t`, called 60 times with small ints, then `{try print of (inc of 9223372036854775807) catch}`, printing `e.kind`
  -> `value`
  tag: `9.223372036854776e+18`, no raise (probed main)
  shape: F  witness: fn-stop inc INT_ONE  ops: INT_ONE
- `A.osr-double-overflow` [R1.3] `define dbl(n, two) as: x is two / i is 1.0 / loop while true: (x is x * two / i is i + 1.0 / if i >= n: return x)`; `{try print of (dbl of [63.0, 2]) catch}`, printing `e.kind`
  -> `value` (2^63 overflows on the 63rd doubling)
  tag: `9.223372036854776e+18`, no raise (probed main)
  shape: O  witness: osr-stop dbl MUL (two SMIs fail MUL's operand guard)  ops: MUL

### B
- `B.type-of-both-num` [R1.3] `print of [type of 3, type of 3.0, (type of 3) == (type of 3.0), num_type of 3]`
  -> `["num", "num", true, "int"]`
  tag: `num_type` undefined
- `ctl.B.type-of` (control) `print of [type of 3, type of 3.0, type of -2]`
  -> `["num", "num", "num"]`, both binaries

### N4
- `N4.div-always-float` [R1.7] `print of [7 / 2, 6 / 2, num_type of (6 / 2)]`
  -> `[3.5, 3.0, "float"]`
  tag: `[3.5, 3, ...]` then `num_type` undefined (probed main for `[3.5, 3]`)
- `N4.floordiv` [R1.4] `print of [7 // 2, -7 // 2, 7.5 // 2, num_type of (7 // 2), num_type of (7.5 // 2)]`
  -> `[3, -4, 3, "int", "float"]` (R1.4 text; N6 adds `.0` to the float at R1.7)
  tag: parse error, `unexpected '/'` (probed main)
- `N4.floor-mod` [R1.4] `print of [-7 % 3, 7 % -3, -7.5 % 2, 7 % 3]`
  -> `[2, -2, 0.5, 1]`
  tag: `[-1, 1, -1.5, 1]`, i.e. fmod (probed main)
- `N4.int-floordiv-zero-raises` [R1.4] `{try print of (7 // 0) catch}`, printing `e.kind`
  -> `value`
  tag: parse error
- `N4.float-div-zero-inf` [R2.2] `print of [1.0 / 0, -1.0 / 0, 1 / 0]`
  -> `[inf, -inf, inf]`
  tag: raises `division by zero` (read)
- `N4.float-zero-div-zero-nan` [R2.2] `x is 0.0 / 0 / print of [x == x, num_type of x]`
  -> `[false, "float"]`
  tag: raises
- `N4.float-mod-zero-nan` [R2.2] `x is 5.5 % 0 / print of (x == x)`
  -> `false`
  tag: raises `modulo by zero`
- `ctl.N4.int-mod-zero-raises` (control) `{try x is 7 % 0 catch}`, printing `e.kind`
  -> `value`, both binaries (probed main)
- `N4.fn-floor-mod` [R1.4] `define m(a, b) as: t is a % b / return t`, called 60 times with `[-7, 3]`; `print of [r, m of [-7.5, 2]]`
  -> `[2, 0.5]` (floor modulo for an int and a float)
  tag: `[-1, -1.5]` (probed main)
  shape: F  witness: fn-stop m MOD (the JIT scanner refuses MOD in round 1)  ops: MOD
- `N4.fn-div-float` [R1.7] `define d(a, b) as: t is a / b / return t`, called 60 times with `[6, 2]`; print the last result
  -> `3.0`
  tag: `3` (probed main)
  shape: F  witness: fn-stop d DIV (SMI operands fail DIV's operand guard)  ops: DIV

- `N4.fn-floordiv` [R1.4] a multi-statement `d(a, b)` returns `a // b`, called 60 times with `[-7.5, 2]`; print the value and kind
  -> `[-4, "float"]` (R1.4 float text)
  tag: parse error
  shape: F  witness: fn-stop d IDIV (the scanner's default refuses IDIV)  ops: IDIV
- `N4.compound-floordiv` [R1.4] apply `//=` to a name, a dict field and list indices, with int and float operands of both signs
  -> `[-4, -4, [-4, -4], "int", "float"]`
  tag: parse error
- `N4.float-floordiv-zero-raises` [R1.4] float/mixed `// 0`, including `0.0 // 0.0` and negative zero
  -> `inf`, `nan`, `inf`, `-inf` (R2.2 / N11: the original temporary error rule explicitly lasted only until N11; #1758 comment 6294926822; row id and four inputs retained)
  tag: parse error

- `N4.float-floordiv-rounding` [R1.4] Python float-divmod quotient at decimal boundaries: `1.0 // 0.1`, mixed `1 // 0.1`, negative pairs, `7.5 // 0.1`, opposite signs, `3.0 // -0.1` quotient snapping and result kind
  -> `[9, 9, 9, 74, -10, -30, "float"]`
  tag: parse error
- `N4.float-floordiv-underflow` [R1.4] `1e-300 // -1e300`, the sign-reversed pair, a positive underflow and result kind
  -> `[-1, -1, 0, "float"]`
  tag: parse error
- `N4.fn-float-floordiv-rounding` [R1.4] multi-statement `rd(a, b)` called 60 times with `[1.0, 0.1]`, then mixed/negative/7.5 and quotient-snapping boundaries
  -> `[9, 9, 9, 74, -30, "float"]`
  tag: parse error
  shape: F  witness: fn-stop rd IDIV (the scanner's default refuses IDIV)  ops: IDIV
- `N4.fn-float-floordiv-underflow` [R1.4] multi-statement `ud(a, b)` called 60 times with `[1e-300, -1e300]`, then the sign-reversed pair
  -> `[-1, -1, "float"]`
  tag: parse error
  shape: F  witness: fn-stop ud IDIV (the scanner's default refuses IDIV)  ops: IDIV
- `N4.compound-float-floordiv-boundaries` [R1.4] `//=` at the decimal boundary on a name and dict field, and both underflow signs on list indices
  -> `[9, 9, [-1, -1], "float", "float"]`
  tag: parse error

### N4b
- `N4b.neg-min-raises` [R1.3] `m is -9223372036854775807 - 1 / {try print of (-m) catch}`
  -> `["value", true]`, the message naming the unary minus
  tag: a double, no raise. **Plant 5's named check.**
- `N4b.abs-min-raises` [R1.3] `m is -9223372036854775807 - 1 / {try print of (abs of m) catch}`
  -> `["value", true]`
  tag: `9.223372036854776e+18`, no raise
- `N4b.floordiv-min-by-neg1-raises` [R1.4] `m is ... / {try print of (m // -1) catch}`
  -> `["value", true]`
  tag: parse error
- `N4b.min-mod-neg1-zero` [R1.4] `m is ... / print of [m % -1, num_type of (m % -1)]`
  -> `[0, "int"]`, with no hardware fault (x86 `idiv` faults on `INT64_MIN % -1`)
  tag: `num_type` undefined
- `N4b.fn-neg-min` [R1.3] `define n(a) as: t is -a / return t`, called 60 times with small ints, then `m is -9223372036854775807 - 1 / {try print of (n of m) catch}`, printing `e.kind`
  -> `value`
  tag: `9.223372036854776e+18`, no raise (probed main)
  shape: F  witness: fn-stop n NEG  ops: NEG

### N5
- `N5.http-port-before-config` [R1.6f] C6: an effective PORT=65536 raises value in early_bind and serve before binding or freezing route configuration. Each caught refusal is followed by successful route registration.
- `N5.net-send-byte-raises` [R1.6f] R1.6d-D1 / C7: matched server builds reject buffer/list bytes 256 and 1.5 before any send; the peer receives only the subsequent valid integral-float payload `ok`. Counts are ints. The raw stored-byte half is `gate.N5.net-byte-boundary` (R1.6f-D2).
- `gate.N5.net-byte-boundary` [R1.6f] `tests/phase2/net_byte_boundary.c` through `tools/phase2_readers.sh`: R1.6d-D1 net_send byte site. Raw stored NaN/infinities, the first-NaN INVALID/diagnostic and valid 255 are checked in both strict modes through the actual client and a real socketpair; a refusal sends no valid prefix (`phase2-net-byte: PASS checks=72 failures=0`). R1.6f-D2 moved it out of the row: compiled and executed once per `--through` at or after R1.6f, outside the rows' per-tier 30 s timeout, in which its amalgamation build timed out.
- `N5.store-handle-fraction-raises` [R1.6f] R1.6f-D1 (#1924 comment 6367017285): all nine shared store handle-reader callers reject a fractional `_store_id` and a fractional `_store_gen` with `value` before store access; no frozen expectation changes.
- `gate.N5.iterator-metadata` [R1.3] `tests/phase2/slot_layer.sh` Part E builds raw iterator states and runs the interpreter and `jit_helper_iter_next`
  -> float controls and both SMI/boxed index/snapshot metadata yield 42; range and malformed states preserve the pinned exhaustion/ignore rules.
  tag: n/a (a C fixture of the four R1.2 refusal sites); final R1.3 arms accept exact C-int indices and clamp snapshots without narrowing.
- `N5.substr-fraction-raises` [R1.6c] `{try print of (substr of ["hello", 1.5, 2]) catch}`, printing `e.kind`
  -> `value`
  tag: `el` (probed main: truncation)
- `N5.store-key-fraction-raises` [R1.6b] `s is store_open of "<tmp>/db" / k is store_put of [s, "c", {"v": 1}] / {try print of (store_get of [s, "c", 1.9]) catch}`
  -> `value`
  tag: returns record "1" (probed main)
- `N5.bitwise-fraction-raises` [R1.5] `{try print of (1.5 | 0) catch}`, printing `e.kind`
  -> `value`
  tag: `1` (the bar critic's probe of the tag; main already raises: #1740)
- `N5.integral-float-converts` [R1.5] `print of [6.0 | 1, num_type of (6.0 | 1), (list_slice of [[1, 2, 3], 1.0, 2.0])]`
  -> `[7, "int", [2]]`
  tag: `num_type` undefined
- `N5.range-fraction-raises` [R1.6b] `{try print of (range of 2.5) catch}`, printing `e.kind`
  -> `value`
  tag: no raise (read: `range_bound` accepts any double inside the int range)
- `N5.gather-index-fraction-raises` [R1.6d] `t is buffer of [2, 3]` filled 10, 11, 12, 20, 21, 22 / `ib is buffer of 2 / ib[0] is 1.5 / ib[1] is 2.0 / {try g is gather of [t, ib] / print of [g[0], g[1]] catch}`, printing `e.kind`
  -> `value` (an index is integer-valued: N5)
  tag: `[11, 22]`: `flat_index_at` truncates 1.5 to 1 (probed main; the critic's `gather.eigs`)
- `N5.gather-list-buffer-indices` [R1.6d] nested-list and shaped-buffer matrices with list and buffer index vectors; buffer indices also cover fractional, out-of-range, and empty vectors
  -> all four container combinations agree by matrix container; invalid indices raise the list-index messages; an empty vector gives an empty list
  tag: the nested-list matrix with a buffer index vector raises `type_mismatch`
- `N5.pcm16-byte-raises` [R1.6d] `b is buffer of 2 / b[0] is 300 / b[1] is 0 / {try buf_from_pcm16le of [b, 0, 1] catch}` printing `e.kind`, then the same with `b[0] is 1.5`
  -> `value` twice (byte values: N5, then 0..255; #1758 comment 6174964306)
  tag: no raise, samples `0.009155552842799158` and `4.577776421399579e-05` (probed main)
- `N5.audio-channel-domain` [R1.6e] R1.6e-D1 (#1922 comment 6355101247): audio_open, audio_capture_open and audio_stream_open reject channels 0, 256, 257, -1 and 1.5 with `value` at the N5/domain reader; 255 and 1 pass that reader (unsupported counts remain SDL's to refuse). Validation precedes SDL/device/tape side effects.
- `N5.at-line-fraction-raises` [R2.6] `x is 10 / x is 20 / print of [what is x at 8.0, what is x at 9.0, what is x at 8] / {try what is x at L catch}` for L = 8.5, 9.9 (x is set on lines 8 and 9 of the row file)
  -> `[10, 20, 10]`, then `value` with `'at' line must be a whole number, got 8.5` and `... got 9.9`
  tag: `10` and `20`: `(int)` truncates 8.5 to line 8 and 9.9 to line 9 (probed `aed64ce3`), a silent wrong answer
- `N5.audio-count-rounds` [R2.6] Q7 magnitude: `len of` each generator (`audio_sine`, `audio_saw`, `audio_square`, `audio_noise`, `audio_sweep`) for `dur = n / 44100`, n = 0.4, 0.5, 2.4, 2.5, 2.6, no device open
  -> counts `0, 1, 2, 3, 3` for every generator (dur * rate rounded half away from zero, Q4)
  tag: `0, 0, 2, 2, 2`: the count truncates (probed `aed64ce3`; the comment there deferred this conversion to R2.6)
- `gate.N5.gfx-byte-boundary` [R1.6e] `tests/phase2/gfx_byte_boundary.c` through `tools/phase2_readers.sh`: R1.6d-D1 pre-registration for the buffer-byte reader's gfx_fb and ppu_render_frame callers. Both reject stored lenient NaN and every infinity with `value`; strict first NaN preserves INVALID/diagnostic before a later infinity. Q1 rejects 1.5 and 256, while integral float 255 succeeds. Actual client calls and rendered/framebuffer sentinels prove that rejection at the first palette byte or first LCDC register stops before the sink changes; the PPU retains its existing progressive writes after valid reads.
- `gate.N5.q7-readers` [R1.6e] `tests/phase2/q7_readers.c` (through the amalgamation, no SDL): `eigs_geom_shape` clips `RECT [-3e9, 0, 6e9, 10]` on a 640x480 drawable area to `[0, 0, 640, 10]` (saturating each argument would give half of that), clips a `LINE` with Liang-Barsky, bounds a `CIRCLE` of radius 3e9 to the visible rows; `eigs_bounded_arg` clamps 300 to 255; `eigs_magnitude_arg` raises `value` on 3e12 for a C `int`
  -> every case as stated
  tag: n/a (a C test of new readers), so it is a gate
- `N5.leaf-buffer-index` [R1.7] `define bat(b, i) as: return b[i] / b is buffer of 3 / print of (bat of [b, 1])`
  -> `0.0` (a buffer element is an f64, Q2)
  tag: `0` (probed main)
  shape: L  witness: leaf-gen bat (an SMI index makes the leaf's INDEX_GET bail in round 1)  ops: INDEX_GET
- `ctl.N5.leaf-float-index` (control) `define nth(xs, i) as: return xs[i] / print of (nth of [[10, 20, 30], 1.0])`
  -> `20` on both (an integral float index converts, N5)
  shape: L  witness: leaf nth (witness probed main: no entries normally, 1 under trace)  ops: INDEX_GET
- `N5.osr-index-set` [R1.3] `define fill(big, n) as: xs is [0, 0, 0, 0] / i is 0.0 / loop while true: (xs[i] is big / i is i + 1.0 / if i >= n: return xs)`; `print of (fill of [9007199254740993, 4.0])` (the critic's `osr_ret`)
  -> `[9007199254740993, 9007199254740993, 9007199254740993, 9007199254740993]` (an integral float index converts, N5; the int is stored exactly)
  tag: four times `9007199254740992` (probed main)
  shape: O  witness: osr fill (the float counter keeps the loop native; the boxed int takes `INDEX_SET`'s C helper; witness probed main: `oadv 123` = `len 123`, 3 native `jit_helper_index_set` calls under gdb)  ops: INDEX_SET NUM_ONE ADD GE JUMP_IF_FALSE SET_LOCAL POP

### N6
- `gate.N6.const-dedup-bits` [R1.7] `tools/phase2_readers.sh` release/asan `const_dedup_bits`: direct `chunk_add_constant` of +0.0 and -0.0 has distinct indices and memcmp-exact stored doubles (R1.7-D4); repeated identical bits deduplicate.
- `N6.float-repr` [R1.7] `print of [3.0, 1e3, -0.0, 0.1 + 0.2, 1e15, 1e16, 1e-05, 0.0001]`
  -> `[3.0, 1000.0, -0.0, 0.30000000000000004, 1000000000000000.0, 1e+16, 1e-05, 0.0001]`
  tag: `[3, 1000, 0, 0.30000000000000004, 1000000000000000, 1e+16, 1e-05, 0.0001]` (probed main for the first seven)
- `N6.int-exact-digits` [R1.7, invariant] `print of [9007199254740993, -9223372036854775807 - 1]`
  -> `[9007199254740993, -9223372036854775808]`
  tag: rounded doubles
- `N6.str-fstring` [R1.7] `x is 2.0 / print of [str of x, f"{x}", str of 2]`
  -> `["2.0", "2.0", "2"]`
  tag: `["2", "2", ...]` (probed main)
- `N6.neg-zero-literal-dedup` [R1.7] `a is 0.0 / b is -0.0 / print of [a, b]`
  -> `[0.0, -0.0]`
  tag: `[0, 0]`. (The constant pool dedup folds `-0.0` into `+0.0`, chunk.c:196; the row pins that a literal `-0.0` survives a chunk that also holds `0.0`.)
- `N6.nonfinite` [R2.5, invariant] `print of [1.0 / 0, -1.0 / 0, 0.0 / 0, -(0.0 / 0)]`
  -> `[inf, -inf, nan, nan]` (never `-nan`)
  tag: raises
- `ctl.N6.small-ints` (control) `print of [1, 2, 3, -4, 100000]`
  -> `[1, 2, 3, -4, 100000]`, both binaries

### N7
- `N7.num-type-float` [R1.3] `print of [num_type of 3.0, num_type of -0.0, num_type of 1e300, num_type of 2.5]`
  -> `["float", "float", "float", "float"]`
  tag: `num_type` undefined. **Plant 6's named check.**
- `N7.num-type-int` [R1.3] `print of [num_type of 0, num_type of -1, num_type of 9223372036854775807, num_type of (2 * 3)]`
  -> `["int", "int", "int", "int"]`
  tag: undefined
- `N7.num-type-non-number` [R1.3] `print of [num_type of "3", num_type of null, num_type of true, num_type of ([1])]`
  -> `[null, null, null, null]` (Lua `math.type` returns fail)
  tag: undefined
- `gate.N7.embed-int` [R1.8] `make embed-smoke` with new rows: `eigs_value_new_int` round-trips 9007199254740993 exactly; `eigs_value_as_int` succeeds on an int and on an integral float, and fails with its flag on 1.5; `eigs_value_is_int` tells the kinds apart; `eigs_value_as_num` converts an int (Q3); `EIGS_TYPE_NUM` answers for both
  -> every case as stated
  tag: n/a (a C test of new embed functions), so it is a gate

### N8
- `ctl.N8.refuse-band` (control) a hot function applies `a & b` to float operands 6.0 and 3.0
  -> `2` on both; the JIT scanner refuses this opcode at R1.3.
  shape: F  witness: fn-stop f BAND  ops: BAND
- `ctl.N8.refuse-bor` (control) a hot function applies `a | b` to float operands 6.0 and 3.0
  -> `7` on both; the JIT scanner refuses this opcode at R1.3.
  shape: F  witness: fn-stop f BOR  ops: BOR
- `ctl.N8.refuse-bxor` (control) a hot function applies `a ^ b` to float operands 6.0 and 3.0
  -> `5` on both; the JIT scanner refuses this opcode at R1.3.
  shape: F  witness: fn-stop f BXOR  ops: BXOR
- `ctl.N8.refuse-shl` (control) a hot function applies `a << b` to float operands 6.0 and 3.0
  -> `48` on both; the JIT scanner refuses this opcode at R1.3.
  shape: F  witness: fn-stop f SHL  ops: SHL
- `ctl.N8.refuse-shr` (control) a hot function applies `a >> b` to float operands 6.0 and 3.0
  -> `0` on both; the JIT scanner refuses this opcode at R1.3.
  shape: F  witness: fn-stop f SHR  ops: SHR
- `ctl.N8.refuse-bnot` (control) a hot function applies `~a` to float operands 6.0 and 3.0
  -> `-7` on both; the JIT scanner refuses this opcode at R1.3.
  shape: F  witness: fn-stop f BNOT  ops: BNOT
- `ctl.N8.refuse-mod` (control) a hot function applies `a % b` to float operands 6.0 and 3.0;
  print `(r == 0)` -> `true` on both. R1.7-D7 (#1758, N6) makes the
  observable text-stable while retaining the hot float-MOD witness program.
  The JIT scanner refuses this opcode at R1.3.
  shape: F  witness: fn-stop f MOD  ops: MOD
- `N8.bitwise-results-int` [R1.5] `print of [6 & 3, 6 | 3, 6 ^ 3, ~0, num_type of (6 & 3)]`
  -> `[2, 7, 5, -1, "int"]`
  tag: `num_type` undefined
- `N8.lua-shifts` [R1.5] `print of [1 << 64, 1 << 63, 1 << -1, -1 >> 1, 8 >> -1]`
  -> `[0, -9223372036854775808, 0, 9223372036854775807, 16]`
  tag: not this (probed main: `1 << 64` is `1`, `1 << 63` a negative double, `-1 >> 1` is `-1`)
- `N8.bit-builtins-int64` [R1.5] `print of [bit_or of [4611686018427387904, 1], bit_shl of [1, 64]]`
  -> `[4611686018427387905, 0]`
  tag: `4.611686018427388e+18`, ...
- `N8.fn-bitwise` [R1.5] `define b(a, c) as: t is a & c / return t`, called 60 times with `[9007199254740993, 9007199254740993]`; print the last result
  -> `9007199254740993`
  tag: `9007199254740992` (probed main)
  shape: F  witness: fn-stop b BAND (the JIT scanner refuses the bitwise ops in round 1)  ops: BAND
- `N8.fn-bitwise-all` [R1.5] `define bits(a, c) as: o is a | c / x is a ^ c / l is a << 1 / r is a >> 1 / n is ~a / return [o, x, l, r, n]`, called 60 times with `[9007199254740993, 2]`; print the last result
  -> `[9007199254740995, 9007199254740995, 18014398509481986, 4503599627370496, -9007199254740994]`
  tag: `[9007199254740994, 9007199254740994, 18014398509481984, 4503599627370496, -9007199254740992]` (probed main)
  shape: F  witness: fn-stop bits BOR (the scanner refuses the bitwise ops)  ops: BOR

### N9
Names, operands and operations follow the decided [#1758 comment 6304880619](https://github.com/InauguralSystems/EigenScript/issues/1758#issuecomment-6304880619); Rust std is the oracle.
- `N9.wrapping` [R1.6g] `print of [i64_wrapping_add of [9223372036854775807, 1], u8_wrapping_add of [255, 1]]`
  -> `[-9223372036854775808, 0]`
  tag: undefined
- `N9.checked-raises` [R1.6g] `{try print of (u8_checked_add of [200, 100]) catch}`
  -> `["value", ...]`
  tag: undefined
- `N9.saturating` [R1.6g] `print of [i8_saturating_sub of [-100, 100], u64_saturating_add of [-1, 1]]`
  -> `[-128, -1]`. A u64 is carried in an int64 bit pattern, so u64 max is `-1`.
  tag: undefined
- `N9.unsigned-ops` [R1.6g] `print of [u64_compare of [-1, 1], u64_to_string of [-1], u64_div of [-1, 2]]`
  -> `[1, "18446744073709551615", 9223372036854775807]`
  tag: undefined
- `N9.fround` [R1.6g] `print of (fround of 0.1)`
  -> `0.10000000149011612`
  tag: undefined

### N10
- `N10.partial-refused` [R1.6b] `{try print of (num of "12abc") catch}`, printing `e.kind`
  -> `value`
  tag: `12` (probed main)
- `N10.radix` [R1.6b] `num` on both hex prefixes, the high bit, all bits and a zero-padded 1, then print each error kind for `0b101`, `0o17` and the three overflows in `N1.hex-range` (#2692)
  -> `[31, 31, -9223372036854775808, -1, 1]`, then `value` five times
  tag: `[31, 31, 9.223372036854776e+18, 1.8446744073709552e+19, 1]`, `0`, `0`, `1.8446744073709552e+19`, `2.0988295476557332e+19`, `3.6893488147419103e+19` (probed v0.46.0)
- `N10.int-or-float` [R1.6b] `print of [num_type of (num of "3"), num_type of (num of "3.0"), num_type of (num of "9223372036854775808"), num of "9007199254740993"]`
  -> `["int", "float", "float", 9007199254740993]`
  tag: `num_type` undefined

### N11
- `N11.sqrt-neg-nan` [R2.2] `x is sqrt of -1 / print of [x == x, num_type of x]`
  -> `[false, "float"]`
  tag: raises `sqrt: argument out of domain` (probed main)
- `N11.log-zero` [R2.2] `print of (log of 0)`
  -> `-inf`
  tag: raises `log: argument out of domain` (probed main)
- `N11.no-clamp` [R2.2] `print of [1e308 * 10, 1e308 * 10 == 1e308]`
  -> `[inf, false]`
  tag: `1e+308` then `true` (probed main for the first)
- `N11.strict-opt-in` [R2.2] (sh row, `EIGS_STRICT=1`) `{try print of (1e308 * 10) catch}`
  -> `value`. Default strict off: the same program prints `inf`.
  tag: `1e+308` under either setting (read: the clamp, not a raise)
- `N11.constant-1e308-converges` [R2.2] the #1746 row: a binding assigned the literal `1e308` 12 times; `print of (converged of x)`
  -> `true`
  tag: `false`, because saturation reads as diverging (#861; probed on the #1746 baseline)
- `N11.fn-overflow-inf` [R2.5, invariant] `define big(a) as: t is a * 10.0 / return t`, called 60 times with `1e308`; print the last result
  -> `inf` (accepted R2.2 status/trap policy bails at magnitude >= inf; stdout was already green on the R2.4 base)
  tag: `1e+308`, the clamp (probed main)
  shape: F  witness: fn-stop big MUL  ops: MUL CONST
- `N11.min-max-nan` [R2.2] `x is (1e308 * 10) - (1e308 * 10) / a is min of [1, x] / b is min of [x, 1] / c is max of [x, 1] / print of [a == a, b == b, c == c]`
  -> `[false, false, false]` (NaN propagates in either argument order: Q8, IEEE 754-2019 `minimum`/`maximum`)
  tag: `[true, true, true]`: the clamp turns `x` into 0 (probed main)
- `N11.sort-total-order` [R2.5, invariant] `x is (1e308 * 10) - (1e308 * 10) / inf is 1e308 * 10 / print of (sort of [3, x, 1, inf, 2])`
  -> `[1, 2, 3, inf, nan]` (Q8: IEEE `totalOrder`, NaN after +inf)
  tag: `[0, 1, 2, 3, 1e+308]` (probed main)
  R2.2 / RULING R22-1 orders mixed zero as `-0.0` before `{int 0, +0.0}`;
  only equivalent ties keep input order. The ordinary `[0fv]` regression
  also checks min/max's zero choices, first equivalent winners, NaN in
  every reduction position and stable NaN keys; this text-output MAP row
  remains R2.5 and its frozen expected output is unchanged.

### N12
R2.1 proves the single-writer payload contract with the C slot test's 63
NaN-payload rows (`tests/phase2/slot_layer.c`) and plant 2. The program row
`N12.nan-payload-tags` remains pending until R2.4 supplies `f64_from_bits`;
its `[R2.1/R2.4]` tag selects that later round, without changing its expected
output below.

- `N12.f64-bits` [R2.4] `print of [f64_bits of 1.0, f64_bits of -0.0, f64_from_bits of 4607182418800017408]`
  -> `[4607182418800017408, -9223372036854775808, 1.0]`
  tag: undefined
- `N12.nan-canonical-bits` [R2.4] `print of (f64_bits of (0.0 / 0))`
  -> `9221120237041090560` (`0x7FF8000000000000`)
  tag: raises
- `N12.nan-payload-tags` [R2.1/R2.4] for every tag-spelling payload `p` in `0xFFF8000000000000, 0xFFF9000000000001, 0xFFFA000000000005, 0xFFFB000000001000, 0xFFFF000000000000`, `x is f64_from_bits of p`, stored in a variable, a list, a dict and a buffer; print `[type of x, x == x, f64_bits of x]` for each
  -> `["num", false, 9221120237041090560]` five times
  tag: undefined. **Plant 2's named check**, run under the plant build with ASan.
  RULING R24-2: the buffer float is reconstructed with `f64_from_bits of (buf_get_bits of [b, 0])`; ordinary `buf_get` and `b[0]` reads are separately tried and must raise `value`. All five expected transcript lines stay unchanged; the five N13 buffer-read rows remain frozen.
- `N12.payload-through-ints` [R2.4] `i is 9218868437227405313 / b is buffer of 1 / buf_set_bits of [b, 0, i] / print of [f64_bits of (f64_from_bits of i), buf_get_bits of [b, 0]]`
  -> `[9221120237041090560, 9218868437227405313]`. Ints and buffer bits keep the payload; a float does not.
  RULING R24-1: the setter returns null like `buf_set`; retain the buffer instead of composing the placeholder calls. Names, subject-first argument order, expected output and meaning are decided; no alias is added.
  tag: undefined
- `N12.fn-nan-canonical` [R2.4] `define nz(a) as: t is a - a / return t`, called 60 times with `x is 1e308 * 10`; `print of (f64_bits of (nz of x))`
  -> `9221120237041090560` (the JIT bails on the NaN result; the interpreter's single writer canonicalizes)
  tag: `f64_bits` undefined
  shape: F  witness: fn-stop nz SUB  ops: SUB
- `N12.leaf-nan-canonical` [R2.4] `define dif(a, b) as: return a - b / x is 1e308 * 10 / print of (f64_bits of (dif of [x, x]))`
  -> `9221120237041090560` (computed in the leaf, written through `slot_from_f64`)
  tag: `f64_bits` undefined
  shape: L  witness: leaf dif  ops: SUB

### N13
- `N13.binary-line-int-errors` [R1.8] warm a two-int addition helper 60 times, then exact int64 overflow and floor-division overflow/zero through written multiline operators; catch the physical operator line and inspect its numeric kind; a negative integer quotient stays exact
  -> `["value", true, "int"]` three times, then `[-4, "int"]`
  tag: floor-division syntax and num_type are absent; int overflow is a double operation (read). Existing Phase2 contracts plus main #1425.
  shape: F  witness: fn-stop binary_add ADD  ops: BINARY_LINE ADD
- `N13.binary-line-parent-restore` [R1.8, invariant] warm a float sum used as a parent index; a null target raises at the right operand line restored after the successful sum; inspect exact int e.line; the final finite call crosses both markers and returns
  -> `["type_mismatch", true, "int"]` then `1.5`
  tag: num_type is absent; the v0.46 anchor predates the landed exact-line contract. Bank ed09f908 and merged probes both produce the exact output with fn RET; classify as an invariant under R1.7-D3.
  shape: F  witness: fn restored_index  ops: BINARY_LINE ADD BINARY_LINE_END INDEX_GET
- `gate.N13.audio-buffer-boundary` [R1.6e] `tests/phase2/gfx_audio_boundary.c` through `tools/phase2_readers.sh`: R1.6d-D1 pre-registration for audio_convert_samples (audio_play, audio_play_loop, audio_stream_push). Stored lenient NaN and every infinity raise `value`; strict NaN retains INVALID and the first diagnostic before a later infinity. Continuous finite samples clamp to [-1,1], then round PCM half away from zero. The fixture drives the actual helper with raw payloads because strict scalar constructors refuse first; no SDL dependency is exercised.
- `N13.json-refuses-inf` [R2.3, invariant] `x is 1e308 * 10 / {try print of (json_encode of [x]) catch}`, printing `e.kind`
  -> `value`
  tag: `1e+308`, the clamp (read; a one-element literal list passes its element, #405). **Plant 3's named check.**
- `N13.store-refuses-nan` [R2.3] `x is (1e308 * 10) - (1e308 * 10) / s is store_open of "<tmp>/db" / {try k is store_put of [s, "c", {"v": x}] catch} / print of (store_count of [s, "c"])`
  -> `value` then `0` (refused, and nothing written)
  tag: no raise, so the count is `1` (read: `1e308 - 1e308` is `0`). **Plant 3's second named check.**
- `N13.int-conversion-refuses` [R2.3, invariant] `x is 1e308 * 10 / {try print of (substr of ["abc", x, 1]) catch}`
  -> `value`
  tag: no raise (read: `(int)` of a clamped 1e308)
- `N13.pcm16-refuses-nan` [R2.6, invariant] `b is buffer of 1 / buf_set_bits of [b, 0, 9221120237041090560] / {try o is buf_to_pcm16le of [b, 0, 1] catch}`, printing `e.kind`. R2.6 restatement: the original sketch stored the NaN with `b[0] is ...`, which R1.6z's buffer store refuses before the quantizer runs; N12 bits (R24-2) are the path that reaches it.
  -> `value` (the quantizer's reader refuses a NaN sample: the #1746 residue)
  tag: no raise, bytes `0, 0` (probed main). Base `aed64ce3` already raises (R1.6 `buffer_read_f64`), so this is an R23-1 invariant; saturation and the no-partial-result half are in `tests/test_phase2_r26_residue.eigs` ([0fz]).
- `N13.at-line-nonfinite-raises` [R2.6] `x is 10 / x is 20 / {try what is x at L catch}` for L = NaN, inf, -inf, 1e300, 3000000000.0, then the int 3000000000
  -> `value` for each: `'at' line must be a whole number, got nan|inf|-inf|1e+300`, then `'at' line 3000000000 is out of range` twice (the float matches the int arm)
  tag: `null` for every float (read: `(int)` of the double, undefined for NaN and out of range; UBSan names vm.c on `aed64ce3`)
- `N13.when-ordinal-nonfinite` [R2.6, invariant] `{try what is x when K catch}` for K = 2.0, 1.5, NaN, inf, -inf, 1e300
  -> `20`, then `value` with `'when' ordinal must be a whole number, got <K>` for each other K
  tag: identical output; the conversion behind it was an undefined `(long long)` cast, which UBSan's float-cast-overflow reports on `aed64ce3` (the ASan lanes run [0fz])
- `N13.grad-index-snapshot` [R2.6, invariant] the #1746 waiver case: a `numerical_grad_rows`/`_cols` loss callback writes NaN into its selector list
  -> both gradients complete over the entry selectors (8 loss calls each); the NaN is never read
  tag: base `aed64ce3` already snapshots selectors (#1889), so the waiver's reason ("the in-loop reads cannot fail") now holds by construction

### N14
- `N14.json-build-int-exact` [R1.3] `json_build` emits an SMI and both int64 endpoints as exact JSON digits
  -> `{"small": 3, "big": 9223372036854775807, "min": -9223372036854775808}`
  tag: big literals round through double.
- `N14.json-encode-int-exact` [R1.3] `json_encode` walks int list and dict slots, including int64 endpoints
  -> `[3,9223372036854775807,{"min":-9223372036854775808}]`
  tag: big literals round through double.
- `N14.json-path-int-exact` [R1.6b] `print of (json_path of ["{\"n\":9223372036854775807}", "n"])`
  -> `9223372036854775807`
  tag: the decoder rounds before the exact text arm (written in R1.2) can read it.
- `N14.encode-kinds` [R1.7] `print of (json_encode of [3, 3.0, 0.1, -0.0])`
  -> `[3,3.0,0.1,-0.0]`
  tag: `[3,3,0.1,0]` (probed main for the first three)
- `N14.decode-kinds` [R1.6b] `v is json_decode of "[3, 3.0, 9223372036854775807, 18446744073709551615]" / print of [num_type of v[0], num_type of v[1], v[2], num_type of v[3]]`
  -> `["int", "float", 9223372036854775807, "float"]`
  tag: `num_type` undefined
- `N14.decode-overflow-raises` [R2.5] `{try print of (json_decode of "1e400") catch}`
  -> `value`
  tag: `1e+308` (read: strtod gives inf, then the clamp)
- `N14.store-exact-digits` [R1.7] `s is store_open of "<tmp>/db" / k is store_put of [s, "c", {"v": 1234567890123456, "f": 0.1 + 0.2, "t": 9007199254740991}] / r is store_get of [s, "c", 1] / print of [r["v"] == 1234567890123456, r["f"] == 0.1 + 0.2, r["t"] == 9007199254740991]`
  -> `[true, true, true]`
  tag: `[false, false, false]`: the record encoder's `%.15g` (#1762's reproduction, identical on main and the tag)
- `gate.N14.db-param-exact` [R1.7] `make db-params-test`: `tests/test_db_params.c` drives `db_build_query` without a server; its number rows bind `1234567`, `9007199254740993` and `0.1 + 0.2`
  -> each bound as exact text (`1234567`, `9007199254740993`, `0.30000000000000004`)
  tag: n/a (a C test, not a program); today's `"%g"` binds `1.23457e+06` (#1762). It needs no PostgreSQL server, so it runs in CI as a gate.

### T1
- `T1.float-kind-token` [R1.3] (sh row) record `x is 3.0 / z is -0.0`, assert the current-format assignment tokens mark both as floats, replay and compare stdout
  -> `float tokens marked`, `float replay identical`
  tag: v6 emits `x=3` and `z=-0`, losing kind. A planted v6-format float writer makes this row fail.
- `T1.v7-header` [R1.3] (sh row) `EIGS_TRACE=t.tape eigenscript p.eigs; head -1 t.tape | cut -d' ' -f1-2`
  -> `V 10` (R2.5 adds IEEE and exact raw-NaN buffer tokens after sync #10 combined the v8 schemas as v9; the row refuses both v8- and v9-stamped tapes before parsing them)
  tag: `V 6`
- `T1.twice-int` [R1.3] (sh row) the Done-when's "record twice": record `define sq(x) as: return x * x / x is 9007199254740993 / y is sq of 94906267 / print of [x, y]` twice (`EIGS_TRACE=t1.tape`, then `t2.tape`); print whether `cmp t1.tape t2.tape` finds them identical; replay `t1.tape` with `EIGS_REPLAY_STRICT=1` and print whether its stdout byte-equals the live run's (the live run computes `sq` in the leaf, the recording on the generic path); print the A records for `x` and `y`
  -> `tapes identical`, `replay identical`, `A 0 x=9007199254740993`, `A 0 y=9007199515875289`
  tag: `A 0 x=9007199254740992`, `A 0 y=9007199515875288` (the tape machinery is deterministic today: two recordings of a program without randomness differ only in recorded nondeterminism, probed main)
- `T1.twice-float` [R1.7] (sh row) the same procedure for `x is 3.0 / y is 0.1 + 0.2 / z is -0.0 / w is 0.1 / print of [x, y, z, w]`
  -> `tapes identical`, `replay identical`, `A 0 x=3.0`, `A 0 y=0.30000000000000004`, `A 0 z=-0.0`, `A 0 w=0.1` (R1.7-D3; the kind on the tape; the exact text is N6's, R1.7)
  tag: `A 0 x=3` and `A 0 z=-0` (read: `%.17g`)
- `T1.int-replay-kind` [R1.3] (sh row) record a replayed `random_int` draw selecting an int literal; print its exact value and `num_type`, then replay and compare bytes
  -> `int replay identical`, `int assignment exact` (the int is carried by the current assignment record; `random_int` retains the float bridge until R1.6)
  tag: `num_type` undefined
- `T1.v6-refused` [R1.3] (sh row) `EIGS_REPLAY=tests/phase2/fixtures/v6.tape eigenscript p.eigs`; print the rc and whether stderr names version 6
  -> `rc!=0 names-6`
  tag: rc 0 (the fixture is its own version). **Plant 7's named check.**
- `T1.twice-inf` [R2.5, invariant] (sh row) the same procedure for `x is 1e308 * 10 / y is -x / print of [x, y]`
  -> `tapes identical`, `replay identical`, `A 0 x=inf`, `A 0 y=-inf`
  tag: `A 0 x=1e+308` (the clamp)
- `T1.twice-nan` [R2.5, invariant] (sh row) the same procedure for `x is (1e308 * 10) - (1e308 * 10) / print of (x == x)`
  -> `tapes identical`, `replay identical`, `A 0 x=nan`
  tag: `A 0 x=0` (the clamp, then `inf - inf` collapses to 0)

The `O cfg` record's current shape is pinned by `O3.ocfg-no-hlow` (its file lists
`# ITEMS: O3 T1`).

### O1
- `gate.O1.oracle-floor` [R3.1] `make observer-oracle EXPECT=ieee,int64` (hosted; CI's required check runs `tools/observer_oracle/ci_lane.sh`), with decision rule 6 as written (RULING R30-4 item 1): no `tests/phase2/oracle_expect.txt` line attributed to #1830 (or tagged `R3`) remains; every one of the 1872 floor verdicts re-measured on the v0.46.0 anchor and kept, zero FINDINGs, every #1830 capability verdict right (`int64_count`, `int64_swing` and the int floor rows in all four arms), both capabilities present. `oracle_expect.txt` is empty; D6 already removed the four `ieee_nan_recover@13 stable` lines when its W + 1-value label changed to false. Recovery latency remains documented in the design, without a declaration
  -> exit 0
  tag: n/a. This is the oracle gate of #1758 Done-when "Observer", so it is a gate, not a row (design §8 Round 3).
- `O1.where-is-value` [R3.1] `x is 2.5 / print of (where is x)`
  -> `2.5` (R3-O4: `where` is the value)
  tag: `0.863120568566631`, an entropy (run on the v0.46.0 build, R3.0; the branch base prints the same)
- `O1.where-is-int` [R3.1] `x is 9007199254740993 / print of (where is x)`
  -> `9007199254740993` (an int prints per N6)
  tag: `6.0443533557040756e-15`, an entropy (run, R3.0; the branch base prints the same)
- `O1.unobserved-jit-sample` [R3.1] `define run(n, a, b)`: `x is a`, then inside `unobserved:` a `loop while i < n:` doing `x is b / x is a`; `return [converged of x, stable of x, oscillating of x]`; called 60 times as `run of [0.0, p, q]`, then LAST as `run of [30.0, p, q]`, with `p is 9007199254740992 / q is p + 1` (ints passed as arguments, so the loop only MOVES them and the JIT compiles it); `print of r` (the round-2 critic's int-move form)
  shape: F  witness: fn-stop run PREDICATE_SLOT  ops: ADD
  -> `[false, false, true]` (the elided samples go through `jit_sample_num_gated` natively; with the exact flag the all-exact window settles only when constant and its unit swings are motion. Witness probed on the branch: `run 61 yes ... adv 133 ... PREDICATE_SLOT`)
  tag: `[true, true, false]` in all three tiers (run, R3.0r3; the branch base prints the same, and so does the plant "inline double ring writes")
- `O1.int-observed-numeric` [R1.3] `a is 3 / b is 140737488355328 / af is 3.0 / bf is 140737488355328.0`, then 12 times `a is a * 2 / b is b * 2 / af is af * 2.0 / bf is bf * 2.0`; `print of [report of a, report of af, report of b, report of bf, num_type of b]`
  -> `["diverging", "diverging", "diverging", "diverging", "int"]`: an SMI (`a`) and a boxed int (`b`, 2^47 and up) are observed exactly as their float twins (the numeric channel, as a double until round 3)
  tag: `num_type` undefined (the reports alone are all `"diverging"` on main, where every number is a double)

### O2
- `gate.O2.predicate-floors` [R3.1] the same `make observer-oracle EXPECT=ieee,int64` run: its line `floor: 1872 verdicts checked, 0 lost` (every predicate's floor compared, not only the total) and its per-predicate SCORED VERDICTS table
  -> at or above every floor
  tag: n/a (the floors are measured on the tag), so it is a gate
- `O2.nan-all-false` [R3.1] `x is 1.0`, 12 times `x is x * 2.0`, then `big is 1e308 * 10.0 / x is big - big`; print the six predicates of `x` (named forms), then `print of [x == x, how is x]`
  -> `[false, false, false, false, false, false]`, `[false, nan]` (#1758 O2: every predicate false at a NaN; `how` of a NaN step is NaN, R3-O4 / STOP-2)
  tag: `[false, false, false, false, false, false]`, `[true, 0]` (the clamp makes `inf - inf` 0; run, R3.0). Branch base: `diverging` true (R2.2's non-finite veto)
- `O2.nan-report-undefined` [R3.1] the same NaN program; `print of (report of x)`
  -> `"undefined"`, printed `undefined` (RULING R30-1 item 6; #1758 O2, #1746)
  tag: `moving` (run, R3.0r2). Branch base: `diverging`
- `O2.inf-diverging` [R3.1, invariant] `x is 1.0`, 12 times `x is x * 1e200`; print the six predicates, then `print of x`
  -> `[false, false, false, false, true, false]`, `inf` (Hardy §60: an infinite current value with no opposite-sign infinity in the window is `diverging`)
  tag: `[false, false, false, false, true, false]`, `1e+308` (run, R3.0). Base-green on `968d9fe4` (R2.2); R3 must keep it while it changes the NaN and alternating-inf rules
- `O2.inf-alternating-oscillates` [R3.1] `x is 1.0`, 20 times `x is x * -1e200` (x alternates +inf/-inf from x_2); print the six predicates, then `print of x`
  -> `[false, false, false, true, false, false]`, `inf` (Hardy §62: it oscillates infinitely; the 16 `ieee_inf_alternating` declarations)
  tag: `[false, false, false, true, true, false]`, `1e+308` (run, R3.0). Branch base: `[false, false, false, false, true, false]`
- `O2.int-counter-2p53` [R3.1] #1830's reproduction: `x is 9007199254740992`, 60 times `x is x * 1 + 1`; `print of [x, converged of x, stable of x, diverging of x, equilibrium of x]`
  -> `[9007199254741052, false, false, true, false]` (#1830's int mechanism at the signal: an exact step has a zero noise floor in the incumbent `raw_diverging`, so the unit steps are non-vanishing motion and both settled tests refuse the window; since the reveal (RULING R30R-2, #2407) Round 3's absolute settled tolerance for an all-exact window is reverted, and this answer is the restored test's)
  tag: `[9007199254740992, true, true, false, true]` (doubles: 2^53 + 1 rounds back to 2^53; run, R3.0). Branch base: `[9007199254741052, true, true, false, false]`
- `O2.int-smi-alternating` [R3.1, invariant] `x is 1000000`, then 20 times `x is 2000001 - x` (SMI-range ints alternating 1000000/1000001); `print of [x, converged of x, stable of x, oscillating of x, diverging of x]`
  -> `[1000000, false, false, true, false]`. Base-green on `968d9fe4` and the tag (the incumbent's raw guard reads the unit swing as motion); under R3-STD it held only through the exact flag on SMI pairs (the plant "exact flag for boxed ints only" read `[1000000, true, true, true, false]`, RULING R30-4 item 4). Since the reveal (RULING R30R-2, #2407) the restored converged/stable tests refuse the unit swing as a raw oscillation with or without the flag, so the row holds either way and that plant is retired (reverted by the reveal (RULING R30R-2))
  tag: `[1000000, false, false, true, false]` (run, R3.0r5, all three tiers; the branch base and the trace tier print the same)
- `O2.int-down-counter-2p53` [R3.1] `x is 9007199254740992`, 60 times `x is x - 1`; `print of [x, converged of x, stable of x, diverging of x, equilibrium of x]`
  -> `[9007199254740932, false, false, true, false]` (the same mechanism, falling; ints run interpreted in every tier until R5)
  tag: `[9007199254740932, true, true, false, true]` (run, R3.0r3). Branch base: `[9007199254740932, true, true, false, false]`
- `O2.harmonic-not-converged` [R3.1, invariant] `h is 1.0 / n is 1.0`, then while `n < 301.0`: `h is h + 1.0 / (n + 1.0) / n is n + 1.0`; `print of [converged of h, diverging of h]` (pins `converged` and `diverging` only, RULING R30-4 item 10: `stable` reads true here under D1, a label-wrong verdict that is the documented slow-divergence residual, so the row does not pin it)
  -> `[true, false]`: reverted by the reveal (RULING R30R-2; #2407). `converged` is the incumbent's test again: at n = 300 the last ten steps 1/(n+1) are each under 1e-3 of h ~ 6.28 (the largest, 1/292 = 0.0034, is 5.5e-4 of h), and the steps shrink, so neither raw test holds (tools/reveal_restored_reference.py, branch mode, gives converged true). `diverging` false is the incumbent's documented honesty bound and is unchanged. Round 3's answer `[false, false]` was STD_converged's, which the reveal did not ship; the row now pins the restored answer as an invariant. Its plant `r31-converged-incumbent` is retired with it (reverted by the reveal (RULING R30R-2))
  tag: `[true, false]` (run, R3.0r5, all three tiers; the branch base prints the same)
- `O2.inverse-growth-not-converged` [R3.1, invariant] #1990's M5 run: `x is 0.0293`, then 120 times `x is x + 1.0 / x`, recording the first iteration at which `converged of x` reads true (`first` starts `null`); `print of [first, x]`
  -> `[11, 37.48239150668529]`: reverted by the reveal (RULING R30R-2; #2407). The incumbent's test reads `converged` first at iteration 11 (tools/reveal_restored_reference.py, branch mode, on x_0 = 0.0293 and x <- x + 1/x: first 11, final x 37.48239150668529). Round 3's answer `null` was STD_converged's, which the reveal did not ship; the row now pins the restored answer as an invariant
  tag: `[11, 37.48239150668529]` (run, R3.0r2; the branch base prints the same)
- `O2.counter-pause-not-converged` [R3.1, invariant] a float counter 0..30, one `+1e-9` step, then 40 more unit steps; `converged of x` asked after the pause and after every later step, counted in `hits`; `print of [[converged of x, stable of x] at the pause, hits]`
  -> `[[false, false], 0]`. Base-green on `968d9fe4` and the tag, and STD_converged keeps it (the window's diameter spans the earlier unit steps); design round 1's rule read `[conv stab]` at the pause
  tag: `[[false, false], 0]` (run, R3.0r2)
- `O2.noisy-loss-improving-count` [R3.1] `loss is 0.2 + 2.0 * (exp of (-0.02 * i)) + 0.1 * u` (Park-Miller LCG, seed 2024.0, i = 0..120); count the iterations i >= 20 at which `improving of loss` is true; `print of hits`
  -> `51` (STD_improving with Keras' own running best, Deviation D2 (RULING R30-3), and reference.py's bounded approximation; the pre-registration's half-window wording gives 42; design round 2's candidate `top` test gave 96)
  tag: `0` (run, R3.0r2; the branch base prints the same)
- `O2.report-noisy-loss` [R3.1] a Park-Miller LCG (`s is (s * 16807.0) % 2147483647.0`, seed 12345.0, exact in doubles) drives `loss is 0.5 + 2.0 * (exp of (-0.03 * i)) + 0.01 * u` for i = 0..60, u in [-1, 1); `print of [report of loss, improving of loss, oscillating of loss]`
  -> `["improving", true, false]` (#1754's corrected `improving`: a new best within the window on a bounded sequence; Keras `mode='min'` with its own running best, Deviation D2; `report`'s ranking is unchanged, RULING R30-2 item 6)
  tag: `["moving", false, false]` (run, R3.0; the branch base prints the same: its contraction band never reads a 0.97-ratio decay as improving, #1771)
- `ctl.O2.noise-oscillates` (control) iid noise of amplitude 1 around 100 (Park-Miller LCG, seed 777.0, 61 values); `print of (oscillating of x)`
  -> `true` on both binaries. #1754 (Hardy §62): iid noise has no limit and does not tend to +-inf, so it oscillates. This replaces the R0 row `O2.noise-not-oscillating`, whose expected `false` contradicted the decided definition and which could not fail on the tag (it prints `true`)

### O3
- `O3.ocfg-no-hlow` [R3.2] (sh row) record `x is 1.0 / x is 2.0 / print of (report of x)` with the binary under test; splice one `cfg` record after the recording's first two records and `echo q | --step` the tape, three times: `O 0 cfg 0.001 0.01 10 0.001` (4 fields), `O 0 cfg 0.001 0.01 8 10 0.001` (5 fields: its h_low 8 is also a valid window, so only a field COUNT can refuse it) and `O 0 cfg 0.001 0.01 10 0.001 99 7` (6 fields); print each rc and whether stderr says `has N fields`
  -> `cfg-4-fields rc=0 names-count=0`, `cfg-5-fields rc=3 names-count=1`, `cfg-6-fields rc=3 names-count=1` (the reader refuses any count but 4: `tape observer-configuration record has N fields, expected 4`; a 4-field parser that ignores the tail installs window 8 and scale 10 from the 5-field record and turns this row red)
  tag: `cfg-4-fields rc=3 names-count=0`, `cfg-5-fields rc=0 names-count=0`, `cfg-6-fields rc=3 names-count=0` (run, R3.0r2; the branch base prints the same)
  witnesses: the row also pins 3 and 0 fields, a fifth nonnumeric field, and a four-field record with a noninteger window (word and fraction); all refuse with exit 3. Each case prints the first stderr line in every tier (off/default/osr/trace). R32-1 also steps through seven install cases (flat: no record, defaults, window 4, scale 1000, dh_small 0.9; slow: no record, dh_zero 1e-7), pinning each label in all four tiers. A four-field window `0x4` must take the existing truncated-record refusal: the window is read in base 10. R32-2 adds no-record start-state witnesses tiny/p1/p2 (improving/stable/moving); positive/ordered-threshold, finite-positive-scale, window 3/65/4294967304 and trailing-scale-junk refusals; accepted window 64; and live string-entropy ec_low/ec_high/es_low/es_high (converged/equilibrium/moving/stable), run live with no spliced tape (the trace tier records the run). Every rc, label or last stdout line and first stderr line is pinned in all four tiers. R32-3 adds the witnesses of a mechanical one-token sweep of the lines R3.2 wrote: junk after `dh_zero` and `dh_small`, a window `.5`, a text scale and a byte above 0x7f after the scale (all `truncated record`); `dh_small` 0 (`thresholds must be positive`); a window of -4294967292 (refused, not narrowed to 4); runs of spaces, a trailing space and a vertical tab as separators (accepted; a vertical tab counts a fifth field); `cfa`, `cfz`, `cfgx` and `cfg` followed by a high byte install nothing while `O win` still applies; the entropy constant bracketed by one-`b` strings of 78 and 77 bytes (0.09896 and 0.100001) for both readers; and the third reader's partial-window `stable`. The fold's four start values are bracketed too: for `dh_zero`, `dh_small` and the scale, two no-record trajectories whose 11-value window diameter sits 2e-8 (relative) either side of the threshold the default implies; ten and eleven repeats for the window; a record `dh_zero` 1e-14 above the diameter and 4.6e-11 above the nearest float (a record value is carried as a double); and `1e-300 1e-299 10 1e300` accepted. R32-4 narrows the entropy bracket to 1e-8 (relative): strings of 5267 and 5049 bytes with entropy 0.1 - 2.8e-10 and 0.1 + 6.6e-10, constant (converged / equilibrium) and grown in 14 steps (moving / stable); a reader comparing against the float `0.1f` is red. `tests/test_embed_observer.c` pins that a direct `observer_predicate_at` read answers exactly 1 on the entropy route. R32-5 pins exact equality: trajectory snapshot dicts with `entropy` 1 / 10 (the strict `<` is false: `equilibrium`, `stable`) and the next double below (`converged`, `moving`), with `last_entropy` and `dH` on the opposite side; `get_observer_thresholds` prints `[0.001, 0.01, 0.1]`; the fold's start `dh_zero * scale`, `dh_small * scale`, `dh_zero * 1000` and `dh_small * 100` at equality and at the next representable bump above; the smallest positive double accepted for `dh_zero` and the scale and the next double above it for `dh_small` (which must exceed `dh_zero`), and the next double above 1e300 refused as a scale. A window-4 record spliced before the seventh statement leaves the stop after the sixth assignment `[moving]` and the last `[converged]`; the same record on a second declared stream leaves stream 0 `[moving]`. R32-6: the record spliced one record later (between the seventh statement's line record and its assignment) leaves that stop `[moving]` and makes the next `[converged]`, so the record's reach is bounded from both sides; and the three refusals (field count, parse, range) are repeated on a second declared stream, where each still exits 3 with its own message; and the field-count refusal is repeated after an accepted record, where it still exits 3. A vertical tab prints as `^` and a byte above 0x7f as `#` in the pinned stderr line.

### O4
- `O4.why-is-displacement` [R3.1] `x is 1 / x is 4 / print of (why is x)`
  -> `3`: an int, because Δv fits int64 (Q5, decided)
  tag: `-0.2780719051126377`, a dH (run, R3.0; the branch base prints the same)
- `O4.why-int-exact` [R3.1] `x` 2^53 then 2^53 + 1; `y` 2^62 then INT64_MAX; `z` INT64_MIN (`(-9223372036854775807 - 1)`) then INT64_MAX; `print of [why is x, why is y, why is z]`, then the three `num_type`s
  -> `[1, 4611686018427387903, 1.8446744073709552e+19]`, `["int", "int", "float"]` (exact where the difference fits int64; INT64_MIN -> INT64_MAX does not, so a float)
  tag: `[0, -6.613633252161577e-18, 0]`, then rc 1 (`num_type` undefined; run, R3.0). Branch base: `[0.0, -6.613633252161577e-18, 0.0]`, `["float", "float", "float"]`
- `O4.why-mixed` [R3.1] `x is 1 / x is 2.5 / a is why is x / x is 4 / b is why is x / print of [a, b, num_type of a, num_type of b]`
  -> `[1.5, 1.5, "float", "float"]` (a mixed pair's Δv is a float, N3)
  tag: rc 1, `num_type` undefined (run, R3.0). Branch base: `[-0.136879431433369, -0.14119247367926868, "float", "float"]`
- `O4.how-is-settledness` [R3.1] `x is 3.0`, then 10 times `x is 3.0` (a full window at rest); `a is how is x`; `y` 1000.0 then 999.0 (`|r| = dh_zero`); `z` 1000.0 then 990.0 (`|r| = dh_small`); `print of [a, how is y, how is z]` (as `b`, `c`)
  -> `[1.0, 0.5, 0.09090909090909091]` (R3-O4: f(r) = dh_zero / (dh_zero + |r|); STOP-1)
  tag: `[1, 0.9900448926511732, 0.8996107587627084]` (run, R3.0). Branch base: `[1.0, 0.9900448926511732, 0.8996107587627084]`. The full-rest reading alone is `1.0` on the base too, so the R0 sketch (rest only) could not fail on the tag; the row now carries both tolerances
- `O4.how-below-dh-small` [R3.1] `x is 1000.0 / x is 995.0 / print of (how is x)` (`|r| = 0.005`, between `dh_zero` and `dh_small`)
  -> `0.16666666666666666`
  tag: `0.9500390899993575` (run, R3.0; the branch base prints the same)
- `O4.how-above-dh-small` [R3.1] `x is 1000.0 / x is 950.0 / print of (how is x)` (`|r| = 0.05`)
  -> `0.0196078431372549`
  tag: `0.47851998973256604` (run, R3.0; the branch base prints the same)
- `O4.how-infinite-step` [R3.1] `x is 1e308 / x is x * 10.0 / a is [why is x, how is x] / x is x * 10.0 / b is [why is x, how is x] / y is 5.0 / c is [why is y, how is y] / print of [a, b, c]`
  -> `[[inf, 0.0], [nan, nan], [null, null]]` (RULING R30-1 item 2: finite -> inf, inf -> inf, no step yet)
  tag: `[[0, 1], [0, 1], [0, 1]]` (run, R3.0r2). Branch base: `[[-1.0231538532253075e-305, 1.0], [0.0, 1.0], [0.0, 1.0]]`

### N11
- `N11.buffer-equal-ieee` [R1.6z] SGD stores -inf, then self-SGD stores NaN; IEEE element comparison: distinct/same NaN false, same infinity true, infinity versus finite false, signed zeros equal; strict modes 0/1 never raise or change math flags. Also exercises list_contains and list_index_of. R1.6z-D1.
- `N11.container-self-equal-ieee` [R1.6z] Raw SGD stores -inf, then self-SGD stores NaN (`fixtures/r16z-container-self-equal.eigs`). Self-comparison of a list, dict, nested list and cyclic list reaching that buffer is false; a finite-buffer list and finite cycle are true. Membership/index search for the NaN-buffer list fail. Strict modes 0/1 never raise or change math flags. A finite shared DAG built as `[x, x]` 40 times compares true within the 30-second row timeout. R1.6z-D2; pre-registered red on d8a9d2c2 before the fix.
- `gate.N11.embed-buffer-get-raw` [R1.6z] `tests/phase2/embed_buffer_get_raw.c` through `tools/phase2_readers.sh` (`release embed_buffer_get_raw`): set/get NaNs, both infinities and negative zero by memcmp; reads SGD-program-stored NaN, with no error or flag change in strict modes 0/1. R2.4 explicitly amends the prior raw-NaN promise: public double crossings canonicalize NaNs, preserve every non-NaN bit and leave raw buffer storage unchanged on reads. Historical gate name and 36-check invocation remain; mechanical gate, compiled outside timed rows.

### N13
- `N13.vm-buffer-index-data` [R1.6z] SGD-stored NaN and both infinities through index; get_at oracle R1.6d-D1: value error, finite-number message (strict NaN first diagnostic/INVALID), line 2 in every execution tier. Sixty finite calls warm the function.
- `N13.vm-buffer-local-index-data` [R1.6z] SGD-stored NaN and both infinities through local-index; get_at oracle R1.6d-D1: value error, finite-number message (strict NaN first diagnostic/INVALID), line 2 in every execution tier. Sixty finite calls warm the function.
- `N13.vm-buffer-leaf-index-data` [R1.6z] SGD-stored NaN and both infinities through leaf-index; get_at oracle R1.6d-D1: value error, finite-number message (strict NaN first diagnostic/INVALID), line 2 in every execution tier. Sixty finite calls warm the function.
- `N13.vm-buffer-iter-data` [R1.6z] SGD-stored NaN and both infinities through iter (128 cells with a backedge; nonfinite copied to final cell); get_at oracle R1.6d-D1: value error, finite-number message (strict NaN first diagnostic/INVALID), line 3 in every execution tier. Sixty finite calls warm the function.
- `N13.vm-buffer-int-index-data` [R1.6z] Dynamic integer index exercises the boxed slow INDEX_GET arm on SGD-stored NaN and both infinities; same get_at error contract at line 2, strict modes 0/1 and all execution tiers.
