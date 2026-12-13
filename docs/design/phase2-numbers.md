# Phase 2 numbers (#1758): design (round 0, revised in design rounds 2 and 3)

Status: design round 3, with R1.1/R1.2 implementation notes and R1.2
fix-round verification in §12. §8's Round 3 section is design sub-round
R3.0 (written on `r3` @ `968d9fe4`, after R2.6's acceptance; rewritten in its
design round 3 around #1758's Round 3 pre-registration). The first program-visible int producer
remains R1.3. Integer boxes are recycled through a list of their own and still never enter the float list. Inventory and prototype measurements below describe the
original design tree. Spec: issue #1758 (Revision 1), its owner decisions (A), (B), (C), the
Q1-Q6 decisions
([comment](https://github.com/InauguralSystems/EigenScript/issues/1758#issuecomment-6171744498))
and the Q7-Q8 decisions
([comment](https://github.com/InauguralSystems/EigenScript/issues/1758#issuecomment-6174302316)).
Evidence base: issue #1746 and the `exp-ieee-p1` branch (canonical NaN, the
single slot writer, the JIT bailing on NaN, refusal inside writers).

Tree measured: `phase2-numbers` at `0740af03` (main, v0.46.0-8). The tag the
Done-when means is `v0.46.0` = `4a3a5c19`.

Companion artifacts:
- `tools/phase2_inventory.py`: the site inventory, the executor matrix, the
  slot-classifier derivation, and the builtin-table check. It writes
  `docs/design/phase2-inventory.txt`.
- `tests/phase2/MAP.md`: every N, O and T item mapped to planned rows, with
  row shapes and tier witnesses.

**What design round 2 changed** (after the blind critic's FAIL on round 0):
- The third numeric evaluator, `vm_leaf_accessor_exec` (vm.c:1856, scanner
  chunk.c:1072, #366), is in the inventory (§1), the JIT/leaf section (§4.5)
  and the map (§7), with every arm, and it gets its own gate (§9.2).
- Every meaning change now coincides with a token change (§2.7). Int
  literals get new opcodes; `OP_NUM_ZERO`/`OP_NUM_ONE` keep their float
  meaning; `slot_as_double` is deleted in R1.1.
- The compile-forced count is re-measured with clang's `unavailable`
  attribute under three configurations (§2.3a), and every site that does
  not stop compiling is classified.
- The slot classifiers are derived, not listed (§2.5), and raw union-member
  reads are in the vocabulary.
- The canonical-form invariant is corrected (§2.1): the lifts box on purpose.
- The builtin table follows the decided Q1 (§6), with the LOSS rows #1762
  found; §11 records Q1-Q6 as decided.
- The test plan has row shapes and tier witnesses (§9).

**What design round 3 changed** (after the critic's FAIL on round 2):
- The `osr` witness proves the loop BODY ran natively: every OSR row is a
  `loop while true:` whose only exit is a `return` right after the claimed
  ops, and the witness requires the OSR record to reach the return sentinel
  (§9.1). Every witness kind now has a negative plant, calibrated on main
  (§9.2); the old form passed a plant with 0 native `INDEX_SET` calls.
- R1.2 is behaviour-preserving and stays so: the builtin readers and
  producers are a named BRIDGE that R1.6 deletes, so every builtin behaviour
  change coincides with a token change, and a per-builtin behaviour table
  gates R1.6 (§2.7, §8, §9.4). The first int value appears at R1.3, and
  §8 lists every consumer converted in that commit.
- `phase2_check.sh --through Rk` checks a round against exactly the rows that
  have landed; R1.1 and R1.2 are mechanical rounds with named gates (§9.2).
- The observer's boxed-int path is mapped and routed (§7, MAP
  `O1.int-observed-numeric`).
- `buffer_read_num` is renamed in R1.6, so the index reads (`gather`,
  `scatter_add`) and the byte reads (`buf_from_pcm16le` and the byte
  consumers) are re-decided there; the compile count is re-measured under the
  Makefile's exact flags and attributed per commit (§2.3a).
- Q7 and Q8 are decided and folded in: a validated `q7` column in the builtin
  table, a geometry reader that clips the whole shape, and IEEE `totalOrder`
  for sorting with NaN propagating through `min`/`max` (§2.6, §6, §11).

Contents:
1. The inventory
2. Representation
3. Measured prototype
4. The JIT and the leaf evaluator
5. N12 and SMI share the NaN space
6. Builtin classification
7. Semantics-to-sites map
8. Round plan
9. Test plan
10. Lua differential tool
11. Decided questions (Q1-Q8)
12. R1.2 verification notes

---

## 1. The inventory

Running `python3 tools/phase2_inventory.py` writes the classified sites to
`docs/design/phase2-inventory.txt`. Each row records a file, scope, token,
syntactic kind and category. Repeated sites in one scope share a row ending
in `xN`. A row without a suffix counts as one. The counts must sum to
`examined` for the tool to write or accept the inventory.

Scopes include functions, dispatcher arms, macro bodies and outermost
file-scope aggregates such as `<struct Token>`. The checker refuses ambiguous rows
when it cannot distinguish their owners. Rows carry no line numbers (#2660),
so moving lines or moving a site within its scope preserves the inventory
when all row counts stay the same. Classification errors still include the
source location (`UNCLASSIFIED: file:line ...`).

**Population.** A site is one occurrence, outside comments and string
literals, of a token of the value model's numeric vocabulary in `src/*.c` and
`src/*.h`. The vocabulary is:
- the type tag `VAL_NUM` and the slot predicates;
- the raw and checked payload accessors and the constructors;
- the raw union members themselves: `.d_` / `->d_` (the slot's double) and
  `.num_` / `->num_` (the Value's double). Inside their three accessor
  macros (`SLOT_NUM_RAW`, `VAL_NUM_RAW`, `VAL_NUM_OFFSET`) they are RAW
  sites; anywhere else they are a `BYPASS`, which the script leaves
  unclassified, so the run fails. This closes the blind spot the critic's
  plant `e_blind_member` (`static double p2_plant_blind(EigsSlot s) {
  return s.d_; }` appended to vm.c) showed: the round-0 oracle stayed green
  on it. The repo's own `tools/num_read_check.sh` (#1637) already refuses
  such a bypass in CI; the inventory now sees it too;
- the clamp (`num_guard`) and the number formatter;
- the double parsers (`strtod`, `atof`);
- the AST literal fields (`AST_NUM`, `data.num`, `num_val`);
- in the JIT files only, the tag-range immediates (`0xFFF8`..`0xFFFF`) and the
  emitters that assume a double (`emit_load_numeric_operand`, the `*sd`
  arithmetic, `cvt*`, `fmod`, ...). The JIT's guards compare raw tag bits and
  name no vocabulary token, so without these the JIT category would hold 40
  sites instead of 127.

**Attribution.** Each site carries its enclosing function. Inside the five
opcode dispatchers it also carries its arm:
- `vm_run_ex` (the interpreter): `CASE(X)`. A macro whose body spells
  `CASE(<its first parameter>)` generates an arm at each invocation, closed
  over chains (`INT_BINOP` -> `INT_BINOP_R` -> `CASE(NAME)`), so
  `NUM_BINOP(SUB, ...)` and `NUM_CMP(LT, ...)` are interpreter arms too;
- `jit_supported_prefix` and `jit_compile_to_thunk` (the JIT scanner and
  emitter): the `if (op == OP_X || ...)` chain, named by its first opcode;
- `chunk_scan_leaf_accessor` and `vm_leaf_accessor_exec` (the leaf scanner
  and evaluator): the `case` labels at the dispatch switch's own depth,
  grouped labels joined (`OP_ADD|OP_SUB|OP_MUL`).

**The key and its blind spot.** The key is the token, so code that handles a
number without naming one is invisible. Four derived checks bound that, and
each can fail the run:
1. Every function that returns or writes out a `double` and whose body
   performs a payload read is a numeric accessor. It must be in the
   vocabulary (its call sites then count as sites) or in a reviewed
   `WRAPPERS` list with a reason. 17 such functions exist. 11 are in the
   vocabulary and 6 are wrappers, for example `tensor_to_flat`, whose
   per-element read is the site.
2. Every `VAL_NUM`/`AST_NUM` must sit in a recognized syntactic position:
   test, case, tag store, type yield, data, or emitter immediate. An
   unrecognized position (for example `1u << VAL_NUM`) is unclassified.
3. **The executor matrix** (`## Executors` in the inventory file). For every
   opcode, the roles that implement it: `interp`, `jit_scan`, `jit_emit`,
   `leaf_scan`, `leaf_exec`. The leaf scanner and the leaf evaluator must
   admit exactly the same opcodes, in both directions (a scanner arm with no
   evaluator arm, or the reverse, fails the run). Today both hold the same
   11: `LINE`, `CONST`, `NUM_ZERO`, `NUM_ONE`, `GET_LOCAL`, `LOCAL_DOT_GET`,
   `INDEX_GET`, `ADD`, `SUB`, `MUL`, `RETURN`. So `OP_NUM_ZERO` and
   `OP_NUM_ONE` have three executors (interpreter vm.c:3257, JIT emitter
   jit.c:2797, leaf evaluator vm.c:1872) and two scanners; the round-0 draft
   named two executors.
4. **The slot classifiers** (`## Slot classifiers`). Every function, or
   dispatcher arm, that tests, dereferences or types an `EigsSlot`, by the
   tokens it names:
   - D1: it names a number test (`slot_is_num`, `slot_is_numeric`,
     `slot_as_double`). All three are renamed or deleted, so the compiler
     forces every D1 entry (58 today);
   - D2: it dereferences (`slot_as_ptr`, `slot_as_heap`, `eigs_slot_ref`)
     without a number test (20);
   - D3: it tests other tags or raw tag bits (23);
   - T: it only reads a slot's `ValType` (`slot_type`, `list_elem_type`,
     `dict_value_type`), 67. A comparison with `VAL_NUM` is compile-forced;
     a comparison with another enumerator is unaffected by ints; a switch is
     forced by `-Werror=switch`.

   Every D2 and D3 entry needs a reviewed row in §2.5's table, with a
   disposition from a fixed set. A missing row and a stale row each fail the
   run. The three classifiers the critic found outside round 0's rule
   (`eigs_slot_ref`, `obs_slot_observable`, `slot_type_name`) are D2/D3
   entries of this derivation.

Also outside the population:
- `src/freestanding/` (`mini_strtod.c`, `mini_fmt.c`), which N1, N6 and N10
  must also reach for the EigenOS profile; the round plan names it;
- code that computes on a double after a counted read extracted it.

**Categories** (one per site; the first matching rule wins). Role rules,
keyed by file or function, come first; otherwise the token's own kind
decides (a)/(b)/(c)/(e).

| | category | sites | kinds |
|---|---|---:|---|
| a | type tests | 384 | TEST 327, CASE 52, DATA 3, YIELD 2 |
| b | payload reads | 530 | READ 414, RAW 116 |
| c | producers | 472 | PRODUCE 373, GUARD 71, WRITE 22, PARSE 3, TAGSET 3 |
| d | JIT emitters and guards | 127 | EMIT 89, RAW 27, PRODUCE 6, TEST 2, GUARD 1, TAGSET 1, WRITE 1 |
| e | number formatting | 14 | |
| f | equality, ordering and hashing | 27 | |
| g | tape encode and decode | 20 | |
| h | JSON, store and db encoders | 70 | |
| i | observer numeric paths | 90 | |
| j | embed API | 64 | |
| | **total** | **1798** | |

`WRITE` is `VAL_NUM_RAW(v) = x`, the NUM_REUSE in-place writes the brief
names as producers. Design round 2 added 25 sites: the raw members inside
their three accessor macros (`RAW`, 3) and `buffer_read_byte`, the byte
reader Q1 changes (`READ`, 22).

Largest files: builtins.c 319, vm.c 304, ext_gfx.c 250, builtins_tensor.c
184, builtins_buf.c 97, jit.c 96. The per-file and per-token tables are in
the inventory file.

**The brief's headline figures, re-measured.** The brief says ~420 `VAL_NUM`,
366 `make_num` and 274 argument reads. Outside comments and literals this
tree has:
- `VAL_NUM` 329, plus `VAL_NUM_RAW` 92;
- `make_num` 368;
- argument and element reads 357 (`eigs_num_arg` 145, `eigs_list_num` 130,
  `eigs_slot_num` 52, the optional and element forms 30).

**Builtins.** The registration table is derived from the
`env_set_local_owned(env, "name", make_builtin(fn))` lines plus the
`ext_names.h` X-lists. It holds 388 names after S10-D2's `proc_read_buf`
retirement (389 after R1.6g, 312 after sync #5). The initial 311-name population was
calibrated against the runtime's own `eigenscript --api --json`
(223 core + 88 extension = 311; equal in both directions). A builtin is numeric when a site is contained in
its function, in a same-file function it calls or names as a value (a
comparator, an op-table entry; closure depth 4), or in the shared formatter
or equality it calls. The current population is 309 numeric builtins (R1.6g N9, minus S10-D2's explicit `proc_read_buf` retirement), and §6
classifies every one. (The closure does not follow a call into another
file, so a header helper that reads a number must itself be in the
vocabulary for its callers to count: `buffer_read_byte` entered the
vocabulary this round, which made `ppu_render_frame` numeric. A one-off scan
of every header inline and every exported function that reads a number and
returns something other than a double found no other such reader: the rest
return a status (`jit_helper_*`, the observer), a slot (`slot_from_value`,
the container writers) or a truth value (`is_truthy`,
`slot_truthy_immediate`).) The script fails if a numeric builtin has no
row, a row names no numeric builtin, a class or loss mark is not one of the
allowed tokens, or the historical `LOSS` scope differs in either direction.
`make_int` is a producer site too: an int-only builtin remains in the numeric
population after its double bridge is removed.

R1.6b aligns the `LOSS` check with §6's historical definition. The fixed set
is generated from the approved pre-migration table at
`0a73adb0612f8612d75393891ae2ba2e1c803663` (document blob
`b2f583afd653e845887045795077823077388442`), and is kept in the inventory
script so archive-based checks need no live git repository. R1.6b-D3
(#1758 comment 6320170738) corrects the omitted historical `http_post`
header loss, adding it to that approved scope. Both adding a
mark outside that scope and removing one inside it fail. A successful
migration therefore need not retain a lossy double path merely to satisfy
the inventory; current builtin membership and classification checks remain.

**Calibration: every check turns red on its plant.** Each plant runs
against a scratch copy of `src/` and of this document (`--src`, `--doc`,
`--no-write`), never the worktree; the unplanted copy passes first. The
recorded round-0 calibration killed all 20 plants below, each by its own
FAIL line. R1.6b replaces G's then-current double-path predicate with the
historical-scope predicate described above; its one-time calibration removes
the `make_int` vocabulary entry and adds/removes historical `LOSS` marks.

| plant | mutation | the red line |
|---|---|---|
| A | `1u << VAL_NUM` appended to vm.c | `UNCLASSIFIED: ... VAL_NUM (VAL_NUM/AST_NUM in an unrecognized position)` |
| B | a new function returning `VAL_NUM_RAW(v)` | `UNCLASSIFIED: ... p2_plant_read (reads a payload and returns/writes a double; not in VOCAB or WRAPPERS)` |
| C | a registered numeric builtin with no row | ``numeric builtin `p2plant` ... has no classification row`` |
| D | class `integer` | `` `abs` has unknown class 'integer' `` |
| E | loss mark `maybe` | `` `type` has unknown loss mark 'maybe' `` |
| F | a row for a non-numeric builtin | ``classification row `keys` names no numeric registered builtin`` |
| G | `LOSS` on a builtin with no double path | `` `type` is marked LOSS but its closure has no double-path token `` |
| H | a row without backticks | `unparsed table line: \| type \| other ...` |
| I | the JIT files removed | `role rule 0 (d ...) matched no site` |
| J | an empty source tree | `examined=0 classified=0` (fails) |
| K | a VOCAB token that never occurs | `VOCAB token never occurs: p2_never_token` |
| L | the `abs` row deleted | ``numeric builtin `abs` ... has no classification row`` |
| M | the critic's `e_blind_member`: `static double p2_plant_blind(EigsSlot s) { return s.d_; }` | `UNCLASSIFIED: vm.c:6733 p2_plant_blind d_ (raw union member outside its accessor macro)` |
| N | the leaf scanner admits `OP_DIV` | `leaf scanner admits OP_DIV but the leaf evaluator has no arm` |
| O | a new function returning `slot_as_ptr(s)` | ``slot classifier `vm.c:p2_plant_deref` has no disposition row`` |
| P | a disposition row for a function that does not exist | ``disposition row `vm.c:p2_gone` names no D2/D3 slot classifier`` |
| Q | disposition `fine` | `` `vm.c:slot_type_name` has unknown disposition 'fine' `` |
| R | `vm_leaf_accessor_exec` renamed | `dispatcher vm_leaf_accessor_exec (leaf_exec) attributed no opcode arm` |
| S | `gfx_clear`'s `q7` column set to `size` | `` `gfx_clear` has a bad Q7 column 'size' (want `-` or an ordered subset of geometry,bounded,magnitude) `` |
| T | `gfx_clear`'s `q7` column set to `-` (its note says continuous) | `` `gfx_clear`: Q7 column '-' disagrees with its note (a continuous parameter must be named in both) `` |

M is the critic's plant verbatim; on the round-0 oracle it stayed green. (On
its first run the plant driver reported T as SURVIVED although the gate
exited 1 with the right FAIL line: the driver's expected-message pattern
did not allow for the quotes around `-`. The pattern was fixed and T
re-run; the gate was never green on it.)

---

## 2. Representation

### 2.1 What every alternative shares: the slot

`EigsSlot` stays a NaN-boxed 64-bit word (`src/value_slot.h`).

| bits (high 16) | meaning |
|---|---|
| `< 0xFFF8` | a double (`slot_is_num` today) |
| `0xFFF8` | null |
| `0xFFF9` | bool |
| `0xFFFA` | **SMI: an int in [-2^47, 2^47), 48-bit two's complement payload** (reserved today, unused) |
| `0xFFFB` | heap pointer; **an int outside the SMI range is a heap-boxed int64 here** |
| `0xFFFC`-`0xFFFE` | reserved |
| `0xFFFF` | sentinel |

- SMI encode: `s.u = 0xFFFA000000000000 | ((uint64_t)i & 0x0000FFFFFFFFFFFF)`.
- SMI decode, sign-extending bit 47 portably:
  `(int64_t)((s.u & PAYLOAD) ^ 0x800000000000) - 0x800000000000`.
  The `(int64_t)(u << 16) >> 16` form relies on implementation-defined right
  shifts.
- Adding or subtracting two SMIs cannot overflow int64 (|a ± b| < 2^48), so
  round 1 computes those in int64 and range-checks the result into SMI or
  boxed. Multiplication can overflow int64 (|a·b| < 2^94), so it always uses
  `__builtin_mul_overflow`, as do boxed operands for every operator. An int64
  overflow raises `value` ((A)).

**Canonical form (all alternatives), corrected in design round 2.** The
round-0 draft said an int in [-2^47, 2^47) is never boxed in any slot, with
`slot_from_heap` normalizing a small box. That cannot hold: the VM boxes
numbers on purpose today, and must keep doing it for ints.
- `vm_slot_lift` (vm.c:826, the store at 834) and `vm_local_lift` (vm.c:717,
  store at 723) materialize an immediate into a heap Value and **overwrite
  the slot with it**, because the caller keeps using that pointer.
  `env_get_hashed` and `env_get_local_hashed` (eigenscript.c:4986-5026) do
  the same through `slot_to_value` plus `slot_from_heap`.
- `vm_push` goes through `slot_bridge_wrap` (vm.c:768), which by contract
  "NEVER emits an immediate": a builtin's boxed result stays a heap slot.
- So a boxed number on the stack or in an env slot is a legal state today
  (the JIT's operand loader already accepts a heap `VAL_NUM` with refcount
  >= 2, jit.c:2343). A boxed small int is the same state.

The invariant that does hold, and that round 1 keeps:
- **Container storage is canonical.** A list item or dict value is an
  immediate number, null, bool, or a heap pointer to a Value that is not a
  number (container.h:4-16). After round 1: a small int is stored as an
  SMI, and a `VAL_INT` box only for an int outside [-2^47, 2^47). It is
  enforced inside the four container writers that already unbox a
  `VAL_NUM` (`eigs_container_slot`, `eigs_slot_adopt`,
  `eigs_slot_store_owned`, `eigs_slot_store_borrow`), not beside their
  callers (the #1746 lesson).
- **The int writers produce the SMI.** `slot_from_int(int64_t)` (new, the
  only int constructor) and `slot_from_value` (an owned Value*, which
  already releases a `VAL_NUM` box into an immediate, eigenscript.c:1862)
  produce an SMI for a small int and a box outside the range.
- **Everything that compares compares by value whenever a box is
  involved.** The only bit-level fast path is "both operands SMI" (equal
  bits iff equal ints). An SMI against a box, or two boxes, compares the
  int64 values; an int against a float uses N2's exact rule.
  `values_equal_impl`, the EQ/NE/compare arms, the sort comparators and
  every hash of a number follow this.

Consequences:
- A writer that skips the small-int rule produces a box where an SMI was
  due. No program can see that: equality, ordering, printing and the tape
  all go by value. The only witness is the C slot test
  (`tests/phase2/slot_layer.c`, §8 R1.1), which drives each writer above
  with every boundary value (±2^47, ±(2^47 - 1), 0, INT64_MIN, INT64_MAX)
  and asserts the resulting tag. That is plant 1's named check (§9.3); the
  round-0 claim that a program row (`N1.canon-eq`) would see it was wrong.
- The JIT `OP_CONST` emitter never meets an int: int literals use new
  opcodes (§2.7, §4.2).

### 2.2 The four alternatives

**Alt 1: `VAL_INT` beside `VAL_NUM`.**
- Value: a new `ValType VAL_INT` with an `int64_t` payload, appended after
  `VAL_BOOL`. `VAL_NUM` keeps meaning a double.
- Slot: SMI plus boxed `VAL_INT`.
- `type of` still answers `"num"` for both ((B)): `val_type_name(VAL_INT)`
  returns `"num"`. `num_type of x` reads the tag.

**Alt 1R (chosen): Alt 1, and the double vocabulary renamed, the ambiguous
accessors deleted.**
- `VAL_NUM` becomes `VAL_FLOAT`, `num_` becomes `f64_`, `VAL_NUM_RAW` and
  `SLOT_NUM_RAW` become `*_F64_RAW`, `slot_is_num` becomes `slot_is_f64`,
  `make_num` becomes `make_float`, `slot_from_num` becomes `slot_from_f64`.
- `eigs_num_arg`, `eigs_list_num`, `eigs_opt_num` and the slot forms are
  deleted. Replacements state intent:
  - `eigs_float_arg` converts an int to a double. It is legal only for
    float-producing builtins.
  - `eigs_int_arg` applies N5's exact rule and raises otherwise.
  - `eigs_number_arg` returns `EigsNum { kind, i, f }` for int-preserving
    builtins.
  - `make_int`.
- Design round 2 extends the list (measured in §2.3a): the AST and token
  literal payloads, `slot_as_double` (deleted), the container f64 helpers,
  `make_num_permanent`, `buf_num_arg`, `finite_num_to_byte` and
  `buffer_read_byte`.
- This is the repo's own precedent: #1637 round 4 renamed the union member to
  `num_` "so no unchecked read compiles" (eigenscript.h:281).

**Alt 2: one `VAL_NUM` with an int/float subtype (Lua 5.4's `TValue`
model).**
- Value: `VAL_NUM` plus a `numkind` field. The payload union holds `num_`
  (double) or `i64_`.
- Slot: SMI plus boxed `VAL_NUM`/INT.
- (B) falls out of the type layer for free: `type of`, `who is` and every
  `== VAL_NUM` test already say "number".

**Alt 3: double-plus-int shadow.**
- As Alt 2, but an int Value also keeps `num_ = (double)i64_`, so every
  existing double read keeps working.
- Slots still need the SMI tag, because a slot has no room for a shadow, so
  the slot work equals Alt 1's.

### 2.3 How many sites change, and what a missed site does

The counts come from the inventory (§1); the token-by-token split was
computed from the site list.

| | sites that must be revisited | how the revisit is forced | what a MISSED site does |
|---|---|---|---|
| **Alt 1** | the 382 TEST and 63 CASE sites (all categories) that should admit ints; reads after them; every producer that should yield an int; JIT producers | CASE only: 62 of the 63 `case VAL_NUM:`/`case AST_NUM:` switches have no `default:`, so `-Werror=switch` names them. TEST sites are not forced. | The int fails `== VAL_NUM` and takes the non-number branch. That raises a type error where the branch raises (loud, acceptable), but returns a **soft default** where the branch is soft. Examples: `what is 5` answers 0 and `who is 5` answers "unknown" (vm.c:5465-5484); `json_encode of 5` writes `null` (builtins.c:998, the one switch with a `default:`). Silently wrong, but never a lossy double. |
| **Alt 1R** | the same sites | **Measured (§2.3a), under the Makefile's exact flags: 1,488 of the 1,798 sites stop compiling (1,450 non-JIT, 38 in the JIT files)**, each attributed to the commit that first forces it (R1.1 223, R1.2 464, R1.3 11, R1.6 743, R2.2 47), plus 53 inside a deleted definition. The other 257 keep a token on purpose, each class with its reason in §2.3a: the AST kind (52), the decided embed accessor (48), the libc parsers (15), the exact-conversion and formatter helpers (9), definitions (44), 86 JIT emitter immediates and helpers reviewed per guard (§4), and 3 `offsetof` uses that a real member rename does reach (measured). | **A compile error.** It cannot exist in code that names the vocabulary. The meaning changes that carry no token are listed with the gate that catches a miss (§2.7); the last `default:` that could absorb `VAL_INT` (builtins.c:998) is removed first in R1.2a. |
| **Alt 2** | payload reads and producers (enforced only if `num_` is renamed); the type tests keep compiling and now admit ints | none for the 382+63 type tests and the 484 checked reads | **A silent wrong number.** After `== VAL_NUM`, a `VAL_NUM_RAW` read of an int reads its int64 bits as a double (5 reads as 2.5e-323). An accessor that converts loses precision above 2^53 silently. In the JIT, three emitters misread with no compiler to catch them: `emit_load_numeric_operand`'s heap arm (jit.c:2343) loads `data.num_` of a boxed int; the `OP_SET_LOCAL` in-place branch (jit.c:3410) writes double bits into an int Value; the `OP_CONST` emitter (jit.c:2816) pushes `VAL_NUM_RAW` bits of an int constant. Constant dedup `const_equal` (chunk.c:212) merges `3` and `3.0`. |
| **Alt 3** | only the sites that need exactness (N2, N3, N6, N8, N14, tape) | none: every existing read compiles and works below 2^53 | **A silently lossy double**, exact below 2^53, so ordinary tests cannot see it. This is precisely the class the brief says to design out. |

### 2.3a The compile measurement (design rounds 2 and 3)

Round 0 claimed 1,449 non-JIT sites stop compiling; that was a token count,
and the critic's compile measured 1,331. Round 2 extended the rename list
and measured 1,416 of 1,798, under three hand-written configurations; the
one it called `server-db` was really every TU with every extension, ZLIB
included (the critic reproduced the count only with ZLIB). Round 3 does two
things: it adds the two token events the plan still lacked (`buffer_read_num`,
renamed in R1.6 so every buffer element read is re-decided, and the clamp,
deleted in R2.2), and it measures under the Makefile's exact flags.

**Method.**
- A scratch copy of `src/`, never the worktree. Each token the plan renames
  or deletes gets a declaration carrying clang's
  `__attribute__((unavailable("P2 ...")))`, so every USE is a compile error
  and the definition stays legal. The macros `SLOT_NUM_RAW` and
  `EIGS_NUM_MAX` are routed through an unavailable `extern`; `VAL_NUM_RAW`
  expands to the unavailable member `num_`.
- The tokens, by the commit that removes them (§2.7):

  | commit | tokens |
  |---|---|
  | R1.1 | `slot_is_num`, `slot_is_numeric`, `SLOT_NUM_RAW`, `slot_from_num`, `slot_as_double` |
  | R1.2 | `VAL_NUM`, the member `num_` (so `VAL_NUM_RAW`), `VAL_NUM_OFFSET` |
  | R1.3 | the AST literal payload `num`, the token payload `num_val` |
  | R1.6 | the bridge (§2.7): `eigs_num_arg`, `eigs_num_arg_slow`, `eigs_list_num`, `eigs_elem_num`, `eigs_opt_num`, `eigs_slot_num`, `eigs_slot_elem_num`, `eigs_slot_opt_num`, `buf_num_arg`, `make_num`, `make_num_permanent`, the container helpers `list_set_num`, `list_append_num`, `list_rewrite_num`, `dict_value_set_num`, `dict_value_rewrite_num`, `list_get_num`, `dict_value_get_num`; `finite_num_to_byte`, `buffer_read_byte`, `buffer_read_num` |
  | R2.2 | `num_guard`, `num_guard_named`, `EIGS_NUM_MAX` |
- clang 18.1.3, `-fsyntax-only -ferror-limit=0`, one translation unit at a
  time, five configurations. Three are the Makefile's own build variants,
  with flags and TU lists read at run time (`make print-FLAGS_<v>`,
  `make print-SRC_V_<v>`); `freestanding` takes `tools/freestanding_check.sh`'s
  flags; `all` adds the TUs no build variant compiles (`eigenlsp.c`,
  `eigsdap.c`, the embed and JIT smoke programs), with every extension on:

  ```
  release      (29 TUs) -Wall -Wextra -Werror=implicit-function-declaration -Werror=switch -Werror=comment
               -Werror=misleading-indentation -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE
               -DEIGENSCRIPT_EXT_HTTP=0 -DEIGENSCRIPT_EXT_DB=0
               -DEIGENSCRIPT_EXT_GFX=1 -DEIGENSCRIPT_VERSION="0.46.0"
  server-db    (35 TUs) the same CFLAGS, -I/usr/include/postgresql -DEIGENSCRIPT_EXT_HTTP=1
               -DEIGENSCRIPT_EXT_DB=1 -DEIGENSCRIPT_EXT_NET=1
               -DEIGENSCRIPT_EXT_GFX=1 (no ZLIB: the Makefile's FLAGS_server-db omits it)
  zlib         (29 TUs) release's flags plus -DEIGENSCRIPT_EXT_ZLIB=1
  freestanding (23 TUs) -O2 -ffreestanding -fno-stack-protector -U_FORTIFY_SOURCE
               -Werror=implicit-function-declaration -Werror=switch -Werror=comment
               -Werror=misleading-indentation -DEIGENSCRIPT_FREESTANDING=1
               -DEIGENSCRIPT_EXT_HTTP=0 -DEIGENSCRIPT_EXT_DB=0
  all          (41 TUs) CFLAGS plus every extension, -DEIGENSCRIPT_EXT_ZLIB=1 included
  ```
- The generated `lsp_stdlib_index.h` is produced into the copy
  (`tools/gen_lsp_stdlib_index.sh <copy>/lsp_stdlib_index.h`).
- An error line and each macro-expansion note under it are mapped back to
  the unmutated copy's line (difflib). A site is **flagged** when its
  file:line carries an error. A flagged site is attributed to the FIRST
  commit whose token errors on its line: that is when a migrator must first
  visit it.

**Results** (the unmutated copy first, as the control):

```
base:  cfg=release tus=29 errors=0      cfg=server-db tus=35 errors=0     cfg=zlib tus=29 errors=0
       cfg=freestanding tus=23 errors=0 cfg=all tus=41 errors=0           (unparsed_failures=0 everywhere)
R3:    cfg=release tus=29 errors=2501   cfg=server-db tus=35 errors=2780  cfg=zlib tus=29 errors=2506
       cfg=freestanding tus=23 errors=1920 cfg=all tus=41 errors=3011     (unparsed_failures=0 everywhere)
inventory sites=1798 (non-JIT 1671, JIT-file 127)
cfg=release      distinct_flagged_lines=1209 sites_flagged=1384 (non-JIT 1377, JIT-file 7)
cfg=server-db    distinct_flagged_lines=1265 sites_flagged=1442 (non-JIT 1435, JIT-file 7)
cfg=zlib         distinct_flagged_lines=1213 sites_flagged=1389 (non-JIT 1382, JIT-file 7)
cfg=freestanding distinct_flagged_lines=866 sites_flagged=1024 (non-JIT 1024, JIT-file 0)
cfg=all          distinct_flagged_lines=1307 sites_flagged=1488 (non-JIT 1450, JIT-file 38)
UNION of the four build configs: sites_flagged=1447; all-TU config adds 41
UNION: flagged=1488 (non-JIT 1450, JIT-file 38)  inside-deleted-definitions=53  not-flagged=257 (non-JIT 168, JIT-file 89)
first forced in: R1.1=223  R1.2=464  R1.3=11  R1.6=743  R2.2=47
errors not naming a planned token: {"cannot take the address of an rvalue of type 'double'": 5}
```

The error totals count a header's error once per TU that includes it; the
distinct lines and the sites are what matter. The five errors that name no
token are an artifact of the `SLOT_NUM_RAW` reroute (it takes an address,
and five uses pass an rvalue); every one sits on a line that also carries
an `unavailable` error, so no site depends on them. Every flagged site has a
first commit.

**The 257 sites that never stop compiling, every one classified:**

| class | sites | why it keeps compiling, and what forces it instead |
|---|---:|---|
| JIT emitter immediates and helpers | 86 | Tag compares (`0xFFF8`/`0xFFF9`/`0xFFFB`/`0xFFFD`) and the `emit_*` helpers. Reviewed per guard in §4.1: an SMI or a `VAL_INT` box fails every consuming guard and bails; the producer emitters keep their float meaning (§4.2). |
| `AST_NUM` | 52 | Under (B) the node kind still means "number literal". Its payload `num` is renamed in R1.3, so all 7 reads of the literal's value are flagged; a site that only tests the kind is right for both kinds. The critic made the same call. |
| `eigs_value_as_num` | 48 | The embed accessor: 40 call sites in `embed_smoke.c` and 6 in `embed_concurrent.c` (the embed test harnesses), plus its definition (`eigs_embed.c`) and declaration (`eigs_embed.h`). Q3 decided it converts an int as `lua_tonumber` does, so "this value as a double" is unchanged; exact ints get `eigs_value_as_int`/`eigs_value_is_int` (R1.8). |
| definitions | 44 | Declarations and bodies of the renamed and deleted names themselves. |
| `strtod` 14, `atof` 1 | 15 | The libc parsers. The lexer's result reaches the renamed `num_val` through `tok_add`, whose store is flagged; the literal's kind changes `tok_add`'s parameter, which forces the call. The JSON, store and trace scalar parsers return `make_num(d)` a few lines on (flagged, R1.6); trace.c:2324 fills a buffer's f64 storage (Q2). After sync11 retires the archived extension readers, the surviving remainder parses the tape's observer config, and `tape_read.c:368`, which feeds the observer replay a double (`tape_read.c:635`); round 1 observes ints as doubles live and on replay alike (§8 risks), and round 3's change to `observer_slot_record_value`'s parameter forces this line. |
| `num_to_i64_exact` 6, `eigs_num_text` 3 | 9 | Pure helpers over a double, unchanged in meaning; every input reaches them through a renamed reader. N6 changes the formatter's output on purpose in R1.7, a token-less change listed in §2.7 with its rows. |
| `VAL_NUM_OFFSET` in jit.c | 3 | `offsetof` uses, which the attribute does not reach. A real rename does: renaming `num_` to `f64_` (and the macro) in a further scratch copy gives exactly 3 errors, jit.c:2367, 2368 and 3471. |
| **total** | **257** | |

**What round 2 got wrong here, and round 3 fixes.** Round 2 kept
`buffer_read_num` (26 unflagged sites) as "a float by contract". Ten of its
38 sites read a value that is NOT a float: byte values (`str_from_bytes`
builtins_buf.c:240, `f64_from_bytes` :284, the zlib input :351,
`buf_from_pcm16le` :754 and :756, `write_bytes` builtins_host.c:1548,
`net_send` ext_net.c:361, and inside `buffer_read_byte` eigenscript.h:1920)
and indices (`scatter_add` builtins_tensor.c:1036, `flat_index_at` :1436, the
`gather` path the critic probed: an index of 1.5 truncates to 1 today). With
`buffer_read_num` renamed in R1.6, all 38 sites are flagged in that commit,
and each is re-decided: `buffer_read_f64` for data, the Q1 byte reader for a
byte, the N5 index reader for an index (§2.6). Without the rename, nine of
the ten lines stayed unflagged in round 2; most sit in a function another
token forces anyway (the `finite_num_to_byte` call a line later), but
`buf_from_pcm16le` names no other token before R2.2's clamp deletion, so
nothing would have made R1.6 visit it.

So the headline is: **1,488 of 1,798 sites stop compiling across the
plan** (first forced: R1.1 223, R1.2 464, R1.3 11, R1.6 743, R2.2 47), 53
more sit inside deleted definitions, and 257 keep a token for the reasons
above. None of the 257 changes meaning without a token event: the ones that
change meaning later do so in a commit listed in §2.7.

### 2.4 The choice: Alt 1R

1. **It is the only alternative whose missed site is loud by construction.**
   Measured: 1,488 of 1,798 sites stop compiling until a person decides,
   site by site, whether the site admits ints and with what semantics
   (§2.3a). Alt 2 and Alt 3 leave 445 type tests and cases plus 484 checked
   reads compiling with a widened or lossy meaning.
2. **The JIT argues for it independently.** All three of Alt 2's emitted
   misreads exist because the emitter checks `type == VAL_NUM` and then loads
   at a fixed offset (`VAL_NUM_OFFSET`). Under Alt 1R a boxed int has another
   type, so the same unchanged code bails (§4).
3. **(B) does not require Alt 2.** (B) is a language-surface decision.
   `val_type_name(VAL_INT)` returns `"num"`, and the `who` interrogative
   answers "number". Lua itself keeps two variant tags under one basic type
   (`LUA_VNUMINT` / `LUA_VNUMFLT` of `LUA_TNUMBER`) and tests the variant
   wherever arithmetic cares, which is Alt 1's shape at the C level.
4. **No measurement favours another alternative** (§3). The slot cost is
   identical for all four; the Value-level type test is one compare (Alt 1)
   against two (Alt 2).

The cost of Alt 1R is the size of the round-1 diff. §8 stages it with
deprecation warnings, so the compiler's warning count is the progress meter
and the final commit deletes the old names. A mechanical `sed` from old name
to new would reintroduce the silent class (`len` returning
`make_float(count)`), so the migration is per site, with the builtin table
(§6) deciding each builtin's accessor and the per-builtin behaviour table
(§9.4) checking it.

### 2.5 The slot classifiers, derived

Nothing produces `0xFFFA` yet. The first SMI producer meets every function
that classifies a slot, and today those guess: "not a number, null or bool"
is taken to mean heap. What an SMI would do, once one exists:
- **pointer misread**: `slot_type` (container.h:92), `eigs_slot_ref`
  (container.h:98), `slot_bridge_unwrap` (vm.c:784), `slot_truthy`
  (vm.c:862) dereference the payload as a `Value *`;
- **silent null**: `vm_slot_lift` (vm.c:826) and `slot_to_value`
  (eigenscript.c:1885) turn the int into null;
- **silently unobserved**: `obs_slot_observable` (vm.c:1630) answers
  "pointer or bool", so the binding answers from no data;
- **unreplayable**: `write_slot` (trace.c:2836) writes `<unknown>`;
- **slow path into a misread**: `slot_as_double` (vm.c:872) returns 0;
- **right by accident**: `slot_type_name` (vm.c:3000) answers `"num"`.

Round 0 listed these by hand and gave R1.1 a rule ("every function holding
both `slot_is_num` and `slot_as_ptr`") that the critic showed misses three of
them: `eigs_slot_ref`, `obs_slot_observable` and `slot_type_name`. Round 2
derives the population instead (§1, check 4, `## Slot classifiers` in the
inventory file):
- **D1 (58)** names `slot_is_num`, `slot_is_numeric` or `slot_as_double`.
  All three are renamed or deleted in R1.1, so the compiler stops at every
  D1 entry. `slot_type`, `slot_bridge_unwrap`, `slot_truthy`,
  `vm_slot_lift`, `slot_to_value`, `write_slot` and every arithmetic and
  compare arm are D1.
- **D2 (20) and D3 (23)** name no number test, so nothing forces them. Each
  has the reviewed row below. The inventory fails on a D2/D3 entry with no
  row and on a row with no entry, and accepts only these dispositions:
  - `guarded`: an SMI can reach it and is handled correctly as written (it
    skips non-pointers, or tests one exact tag);
  - `smi-arm`: R1.1 adds an explicit SMI arm;
  - `refuse`: R1.1 makes it abort on an SMI, and on any tag it does not
    handle, so a caller missed later fails loudly instead of misreading;
  - `not-a-classifier`: it writes bits (a constructor, a bool result) and
    classifies nothing.
- **T (67)** only reads a slot's `ValType` (§1).

The three the critic named are now derived entries: `eigs_slot_ref` (D2,
refuse), `obs_slot_observable` (D3, refuse) and `slot_type_name` (D2,
smi-arm).

**R1.1's C slot test** (`tests/phase2/slot_layer.c`) reaches the static
classifiers by including the single-file amalgamation (`make amalgamation`,
#397, which already leaves out the CLI's `main`). Its population is the
inventory file's D1/D2/D3 function entries (the file lists them; the test's
generator reads each signature from the source and keeps those whose first
parameter is an `EigsSlot`); it asserts `examined` equals that count and is
above zero. Each
entry is called under ASan with hand-built SMI slots at the boundary values
(0, ±1, ±(2^47 - 1), -2^47): a `refuse` entry must abort (in a forked
child), and every other entry must return without a sanitizer report, with
the int's Value, type name or truthiness where it returns one. This runs in
R1.1, before any program can produce an SMI.

**As implemented in R1.1 (reported as design deviations in the R1.1
result).**
- **The table covers D1 too.** The rename made the compiler stop at every D1
  entry, but a rename can be typed without a decision, so every D1, D2 and
  D3 entry now has a reviewed row below (98 after R1.1), and the inventory
  fails on a slot classifier of any class without one.
- **A fifth disposition, `unwired`.** Some D1 arms need what R1.1 does not
  have: an int Value (`make_int`, R1.3), the int ValType (R1.2a), or tape v7
  (R1.3). Each calls `eigs_int_unwired(who, bits)`, which aborts naming the
  reader. R1.2 completed `slot_type` and `slot_view` when `VAL_INT`
  became available; it also completed `slot_int_value`'s boxed reader.
  R1.3 deletes `eigs_int_unwired`, so the remaining arms in this group stop
  compiling in the commit that makes ints reachable (2.7): `slot_to_value` (the one
  place that boxes an SMI: the lifts, `slot_bridge_unwrap`, `eigs_slot_box`
  and the `*_get_return` readers route there), `write_slot`, and `slot_from_int`'s out-of-range arm (the `VAL_INT` box).
- **The permanent refusals** (`refuse`) go through `eigs_slot_refuse(who,
  slot)`, which prints the bits and aborts; `slot_as_ptr` refuses a non-heap
  slot under ASan and `-DEIGS_SLOT_CHECKED`. Readers that used to turn an
  unknown tag into null or `<unknown>` (`slot_to_value`, `vm_slot_lift`,
  `write_slot`) refuse it now; no slot carries such a tag today.
- **The C slot test's population** is
  `tools/phase2_inventory.py --slot-population` (33 entries after R1.1);
  `tests/phase2/slot_layer.sh` compares it with the entries the test
  examined, both ways. The test also runs a tag matrix (a double, the
  canonical NaN, -0.0, null, both bools, an SMI, a heap pointer, the
  reserved tags and the sentinel against the predicates and the deciding
  readers) and plant 1's named check (`slot_from_int` over the boundary
  values). Its ABORT rows run in forked children and must name the reader.

**As corrected in the R1.1 fix round (the R1.1 critic's FAIL).**
- **The four type-error arms are `unwired`, not `guarded`.** `NUM_CMP`
  (`< > <= >=`), `INT_BINOP_R` (`& | ^ << >>`), `CASE(NEG)` and
  `CASE(BNOT)` met an SMI with the type error naming `num`; inside a `try`
  that error became a wrong value (`r is xs[0] < 6` with an SMI 5 gave
  `false`, the float control `true`). "Handled correctly as written" was
  false. Each now refuses through `eigs_int_unwired`, so R1.3, which deletes
  the token, cannot compile until each has its int arm. All four are tied to
  **R1.3**, bitwise included: R1.3's int literals reach `&` at once
  (`tests/bench_dmg_shape.eigs:21`, `c.a is c.a & 255`), and §8 already
  gives bitwise operators exact int64 operands at R1.3, with R1.5 changing
  only the shift rule.
- **The tag matrix covers every entry.** Each of the 33 population entries
  meets all twelve kinds (a double, the canonical NaN, -0.0, null, false,
  true, an SMI, a heap pointer, the three reserved tags and the sentinel),
  each kind with its expected outcome: a value, a refusal naming the reader,
  or a raise. The runner requires the MATRIX set to equal the population.
- **Part D drives the operator arms through the VM.** A host builtin
  (`phase2_poke`) writes an SMI into a list element, and a program then
  applies each refusing operator to it, plain and inside a `try`: each must
  abort naming its arm, where the float control computes the value.
- **The slot test builds at -O0** (about 41 s instead of 162 s, and well
  under -O2's 602 MB peak), after the warnings #1775 listed were fixed:
  `builtin_tensor_gather`'s missing return, and the maybe-uninitialized
  locals behind `num_to_i64_exact` and `vm_index_resolve`. The first fix
  round initialised those locals at all nine declarations, which cost
  +2.07% Ir on DMG and +4.17% on a JIT-off float loop (the second R1.1
  critic). Moving the write into the readers instead (`slot_f64_value`
  writing 0.0, or the slot's bits, when it answers 0; `vm_index_is_int`
  writing on both paths) cost the same: measured with callgrind, any of
  them changed `vm_run_ex`'s code, +3.8% (+0.44% for `vm_index_is_int`
  alone) on the float loop, which executes neither failure path. What
  stays is the initialisation at exactly the three declarations GCC
  flags at -O1 (`INT_BINOP_R`'s `_ad`/`_bd`, the `i` of `CASE(INDEX_SET)`
  and of `jit_helper_index_set`): against R1.1, -0.0001% on the JIT-off
  float loop, +0.0001% with the JIT, -0.08% on the DMG canary.
- **A build warning fails the slot test under gcc only.** gcc is the
  reference toolchain for #1775's class (-Wreturn-type,
  -Wmaybe-uninitialized at -O0/-O1). R1.1's macOS lane (clang) printed 103
  warnings the gcc build does not have (-Wdefault-const-init-field-unsafe
  on `EigsView`), which the main clang build prints too. Under any compiler
  other than gcc (asked through its predefined macros: `__GNUC__` without
  `__clang__`) the slot test follows the main build's policy on that
  platform: warnings print, and only the -Werror set fails.
- **Its runner reads each tool on its own channel.** The scan and the test
  each have a grammar; a line outside it, or any stderr, is a FAIL that
  prints the line (the R1.1 critic: Python 3.13's DeprecationWarning on the
  scan's stderr was read as two classifiers). The Python runs with `-W
  error`.
- **"The int's Value"** cannot be checked in R1.1: no int Value kind exists,
  so allocating readers were ABORT rows. R1.2 turned `slot_type` and `slot_view` into RETURN rows as scheduled
  with the Value type (the R1.2i follow-up completed them). Their boxed
  companion `slot_int_value` was completed in the same follow-up.
  `slot_to_value` and the readers that allocate an int Value remain ABORT
  rows until R1.3 introduces `make_int`.

<!-- slot-table:begin -->
| name | disposition | what an int (an SMI) does there, as of R1.1 |
|---|---|---|
| `builtins.c:bool_gate_name` | guarded | skips every non-pointer slot (`!slot_is_ptr`); an SMI is never a builtin (D2) |
| `builtins.c:sort_cmp_str` | guarded | reached only after `builtin_sort` proved every element a string (its homogeneity test names `VAL_NUM`, compile-forced) (D2) |
| `builtins_host.c:ls_entry_cmp` | guarded | sorts the string entries `ls` built itself (D2) |
| `container.h:dict_value_get_f64` | guarded | final float-storage reader: an SMI returns 0 without writing the output; no allocation or ownership transfer (D1) |
| `container.h:dict_value_get_int` | smi-arm | final int-storage reader: exact SMI or boxed int payload; no allocation or ownership transfer (D1) |
| `container.h:dict_value_get_ref` | smi-arm | NULL for an SMI or a double (container.h:137); since R1.3 a boxed int (\|i\| >= 2^47) is a heap slot and comes back as its non-NULL `VAL_INT` Value, so the caller types the element before reading it (D1) |
| `container.h:dict_value_get_return` | smi-arm | an int element returns a fresh int Value through `slot_to_value`, the one SMI boxer (unwired until R1.3) (D1) |
| `container.h:eigs_container_slot` | not-a-classifier | the canonicalizing Value-to-slot writer (R1.2): it reads a Value, not a slot, and writes the bits; a `VAL_INT` box becomes an SMI inside [-2^47, 2^47) and stays a heap slot outside it (2.1) (D3) |
| `container.h:eigs_slot_adopt` | guarded | decides ownership from what `eigs_container_slot` returned (compile-forced); a small int comes back as an SMI and its box is released (D3) |
| `container.h:eigs_slot_box` | smi-arm | an SMI is boxed as an owned int through `slot_to_value`; floats retain `make_num` (R1.3) (D1) |
| `container.h:eigs_slot_ref` | refuse | an immediate double or an SMI was dereferenced as a pointer; every caller tests for a number first. R1.1 aborts on any slot that is not a pointer, null or bool, so a caller missed later fails loudly (D2) |
| `container.h:eigs_slot_store_borrow` | guarded | an SMI is canonical storage and comes back as it is, with no reference to take (D1) |
| `container.h:eigs_slot_store_owned` | guarded | an SMI is canonical storage and comes back as it is, with no reference to release (D1) |
| `container.h:list_get_f64` | guarded | final float-storage reader: an SMI returns 0 without writing the output; no allocation or ownership transfer (D1) |
| `container.h:list_get_int` | smi-arm | final int-storage reader: exact SMI or boxed int payload; no allocation or ownership transfer (D1) |
| `container.h:list_get_ref` | smi-arm | NULL for an SMI or a double (container.h:133); since R1.3 a boxed int (\|i\| >= 2^47) is a heap slot and comes back as its non-NULL `VAL_INT` Value (D1) |
| `container.h:list_get_return` | smi-arm | an int element returns a fresh int Value through `slot_to_value` (unwired until R1.3) (D1) |
| `container.h:slot_type` | smi-arm | an SMI's type is `VAL_INT` (R1.2); any other unknown tag refuses instead of being read as a pointer (D1) |
| `container.h:slot_view` | smi-arm | an SMI's facade is an exact `VAL_INT` view (R1.2) (D1) |
| `eigenscript.c:#define GC_EDGE_TABLE` | guarded | a GC edge exists only for `slot_is_ptr`; an SMI has no edge (D2) |
| `eigenscript.c:ent_child_slot` | smi-arm | an int's entropy is its double's: the numeric channel until round 3 (design 7) (D1) |
| `eigenscript.c:env_get_hashed` | guarded | a non-pointer slot goes through `slot_to_value` (compile-forced) and comes back boxed: the lift boxes on purpose (§2.1) (D2) |
| `eigenscript.c:env_get_local_hashed` | guarded | as `env_get_hashed` (D2) |
| `eigenscript.c:gc_collect_at_exit` | guarded | skips every non-pointer slot (D2) |
| `eigenscript.c:module_ns_project` | guarded | an int skips the float-over-float rewrite: `slot_to_value` boxes it and the dict store re-canonicalizes it (D1) |
| `eigenscript.c:observer_entropy_now` | smi-arm | an int is the numeric kind, as its double (D1) |
| `eigenscript.c:slot_from_value` | not-a-classifier | the adopting Value-to-slot writer (R1.2): it reads a Value, not a slot, and writes the bits; a `VAL_INT` box becomes an SMI inside [-2^47, 2^47) (its box released) and stays a heap slot outside it (2.1) (D3) |
| `eigenscript.c:slot_to_value` | smi-arm | the one SMI boxer: a fresh owned `make_int` preserves the exact value (R1.3); an unknown tag refuses (D1) |
| `ext_store.c:store_json_encode_slot` | smi-arm | an int is written as its exact digits (design 7) (D1) |
| `jit.c:emit_buffer_operand` | guarded | The emitted tag check precedes SMI sign extension. Other slots must be finite binary64 values. |
| `jit.c:emit_dict_number_check_rsi` | guarded | A dictionary cache hit copies a float or SMI between slots unchanged. Heap values and other tags use the helper. |
| `jit.c:emit_smi_binop` | guarded | Both operand tags are SMI before signed payload arithmetic or comparison. Overflow leaves the original slots for the interpreter. |
| `jit.c:jit_compile_to_thunk/OP_INDEX_GET` | guarded | The shared INDEX_GET/SET emitter checks the heap tag and buffer type before reading either the count or the data pointer. |
| `jit.c:jit_compile_to_thunk/OP_INT_CONST` | guarded | Canonical integer constants need a counted reference only outside the SMI range. The same decision controls POP. |
| `jit.c:jit_compile_to_thunk/OP_EQ` | not-a-classifier | writes the bool result bits (D3) |
| `jit.c:jit_compile_to_thunk/OP_NEG` | not-a-classifier | the NOT arm writes bool result bits (D3) |
| `jit.c:jit_compile_to_thunk/OP_NULL` | not-a-classifier | the constant arm writes null and bool bits (D3) |
| `embed_smoke.c:main` | guarded | C smoke fixture checks a known result-list slot with slot_is_bool before reading its bool payload (R1.6z-D1) |
| `jit_smoke.c:run_bool_cases` | not-a-classifier | test harness: expected bool bits (D3) |
| `jit_smoke.c:run_buffer_cases` | not-a-classifier | The smoke fixture checks that the smallest and largest immediates store exactly as doubles. |
| `jit_smoke.c:run_numeric_cases` | not-a-classifier | Builds the minimum and maximum immediate integers for entry and OSR execution tests. |
| `jit_smoke.c:numeric_smoke_row` | not-a-classifier | R2.1 test harness: compares the emitted completion sentinel with expected bool bits; synthetic slot/advance assertions, not a runtime classifier (D3) |
| `jit_smoke.c:run_index_bail_cases` | guarded | test harness: an exact null test of a result (D3) |
| `trace.c:trace_source_replay` | guarded | source-size metadata requires `VAL_INT` before the exact int reader; a rejected float is read only for main's unchanged diagnostic (sync #5, #1885) (D1) |
| `trace.c:write_slot` | smi-arm | v9 retains R1.3's exact int digits and float point/exponent markers; an unknown tag refuses (D1) |
| `value_slot.h:#define slot_as_heap` | refuse | alias of `slot_as_ptr` (D2) |
| `value_slot.h:slot_as_ptr` | refuse | the raw dereference: R1.1 refuses a non-heap slot in ASan builds and under `-DEIGS_SLOT_CHECKED` (the C slot test) (D2) |
| `value_slot.h:slot_decref` | guarded | acts only on tag `0xFFFB`; an SMI has no refcount (D3) |
| `value_slot.h:slot_f64_value` | guarded | the float reader (was vm.c's `slot_as_double`): answers 0 for an int, so each caller decided where an int goes (D1) |
| `value_slot.h:slot_false` | not-a-classifier | constructor (D3) |
| `value_slot.h:slot_from_bool` | not-a-classifier | constructor (D3) |
| `value_slot.h:slot_from_heap` | guarded | maps null and bool Values to their immediates and every other Value to a heap slot, so a `VAL_INT` box stays a box: the lifts depend on that (§2.1) (D3) |
| `value_slot.h:slot_from_int` | not-a-classifier | the one int writer: an SMI inside [-2^47, 2^47), otherwise an owned `VAL_INT` box with all int64 bits (R1.3) (D3) |
| `value_slot.h:slot_incref` | guarded | as `slot_decref` (D3) |
| `value_slot.h:slot_int_value` | smi-arm | an SMI's int, or a heap `VAL_INT`'s exact int64 (R1.2) (D1) |
| `value_slot.h:slot_is_bool` | guarded | exact tag test (D3) |
| `value_slot.h:slot_is_f64` | guarded | the double test (was `slot_is_num`): an SMI answers 0 (D1) |
| `value_slot.h:slot_is_heap` | guarded | exact tag test (D3) |
| `value_slot.h:slot_is_null` | guarded | exact bit test (D3) |
| `value_slot.h:slot_is_ptr` | guarded | exact tag test (D3) |
| `value_slot.h:slot_is_smi` | smi-arm | the SMI tag test (D1) |
| `value_slot.h:slot_null` | not-a-classifier | constructor (D3) |
| `value_slot.h:slot_smi_val` | smi-arm | an SMI's int, sign-extending bit 47 without a right shift (2.1) (D1) |
| `value_slot.h:slot_true` | not-a-classifier | constructor (D3) |
| `value_slot.h:slot_truthy_immediate` | smi-arm | an int is truthy when it is not 0, like a double (D1) |
| `vm.c:vm_run_ex/CASE(MOD)` | smi-arm | two SMIs and a nonzero divisor use the operator API’s floor remainder helper. All other pairs still enter the full operator, including the zero-divisor diagnostic (D1) |
| `vm.c:#define ARITH_FAST` | smi-arm | two SMIs use checked `vm_int_arith` directly. Float pairs can reuse a box. Boxed integers and mixed pairs use the remaining numeric arms (D1) |
| `vm.c:#define GENERIC_CMP` | smi-arm | two SMIs and two floats compare inline; every other equality pair goes to `generic_equality`, and every other ordered pair goes to `ordered_comparison` (D1) |
| `vm.c:generic_equality` | smi-arm | exact and floating numbers are compared by value; every non-number pair is borrowed by `values_equal_op` after conversion to Values (D1) |
| `vm.c:#define INT_BINOP_R` | smi-arm | two exact integer slots (`slot_int_value`: an SMI or a boxed int) take the int64 result inline; every other pair goes to the generic export (D1) |
| `vm.c:#define INT_ARITH` | smi-arm | two exact integer slots use checked int64 arithmetic; the result is an SMI when it fits and an owned int box otherwise, and overflow raises (R1.3) (D1) |
| `vm.c:#define READ_SLICE_BOUND` | smi-arm | an int bound is its value when a C `int` holds it, else a value error (D1) |
| `vm.c:ordered_comparison` | smi-arm | the shared ordered slow path handles strings, exact and floating numbers, unordered results, and type errors; pointer payloads are read only after both operands are proved strings (D1) |
| `vm_jit.c:jit_helper_integer_pair` | guarded | Both integer operands are checked before arithmetic. SMIs convert exactly to binary64 for true division, mixed arithmetic and mixed comparison. Overflow or a refused pair leaves both slots intact. |
| `vm_jit.c:jit_helper_dot_get` | guarded | a non-null field is pushed as its bits; an SMI is a valid stack slot (D3) |
| `vm_internal.h:vm_index_get` | smi-arm | Both tiers borrow the heap target after a tag check, read a valid list or buffer slot without boxing, then drop the target and index. Refusals use the original slots for diagnostics (D2) |
| `vm_internal.h:vm_container_index` | smi-arm | Borrow the index. Normalize negative SMIs in int64 and prove the bounds before narrowing. Float indices still require exact conversion (D1) |
| `vm.c:vm_index_get_slow` | guarded | both operands materialize through `slot_to_value`; the dictionary arm boxes every non-null field, including an SMI (D3) |
| `vm_internal.h:vm_index_set` | smi-arm | Lists preserve the immediate value kind and buffers convert an SMI exactly to double. The fallback transfers all three owned slots through `slot_bridge_unwrap` (D1) |
| `vm_jit.c:jit_helper_iter_next` | guarded | state must be a pointer; index and snapshot metadata use the exact checked iterator readers, matching CASE(ITER_NEXT) (R1.3) (D1) |
| `vm_jit.c:jit_helper_local_idx_dot_get` | guarded | as `jit_helper_dot_get` (D3) |
| `vm.c:loop_counter_load` | smi-arm | private stack counters use slot_int_value: an SMI or a boxed int is exact; any non-int is an internal error (sync 10 #1906) (D1) |
| `vm.c:loop_counter_store` | smi-arm | exact int64 counter updates use slot_from_int; SMI writes need no ownership work, otherwise the prior slot is released and the new SMI or int box is owned (sync 10 #1906) (D1) |
| `vm.c:loop_iter_store` | smi-arm | public loop counts are exact ints; a same-kind in-range SMI update avoids boxing, while other counts publish make_int through the environment setter, with shared writes locked (S9-K1/sync 10 #1906) (D1) |
| `observer_dump.c:obs_dump_scope` | smi-arm | an int's entropy, as its double (D1) |
| `observer_dump.c:obs_dump_value` | smi-arm | an int prints as its exact digits (D1) |
| `value_slot.h:observer_slot_is_numeric` | smi-arm | R3.1 tests the numeric kind without converting the original slot (D1) |
| `eigenscript.c:observer_number` | smi-arm | R3.1 copies an int64 payload exactly and keeps its kind alongside the floating arithmetic view (D1) |
| `eigenscript.c:observer_slot_from_trajectory` | guarded | R3.1 exact flags are bools after a slot_is_bool guard; numeric samples retain their original slot kind (D3) |
| `vm_internal.h:obs_slot_observable` | refuse | answered "pointer or bool", so an SMI was silently unobserved. R1.1 aborts on an SMI or a reserved tag; every caller routes a number to `obs_slot_num` first. A BOXED int is a pointer and goes to `observer_slot_update(Value *)`, whose number arm (eigenscript.c:785) R1.2's `VAL_NUM` rename forces (§7, O map) (D1 since R1.1: it names `slot_is_f64`) |
| `vm_internal.h:obs_slot_value` | guarded | called only after `obs_slot_observable` answered true (pointer or bool) (D2) |
| `vm_internal.h:slot_bridge_unwrap` | smi-arm | an SMI materializes as an owned exact int through `slot_to_value` (R1.3) (D1) |
| `vm.c:vm_bit_operand` | smi-arm | an int64 operand is read exactly; float operands keep the #1740 conversion rule (R1.3) (D1) |
| `vm.c:vm_number_compare` | smi-arm | int and cross-kind comparisons use exact N2 order, without double rounding (R1.3) (D1) |
| `vm_internal.h:vm_iter_source` | guarded | the interpreter and JIT helper borrow the source pointer only after a heap tag check. Other slots pass through `list_get_ref`, which returns NULL for an SMI or float, preserves null and bool singletons and refuses reserved tags (D2) |
| `vm_internal.h:vm_iter_index` | smi-arm | index metadata accepts an exact int in the C-int range, otherwise exhausts without narrowing (R1.3) (D1) |
| `vm_internal.h:dict_set_cached_immediate` | smi-arm | An immediate float or SMI needs no retained reference. The cache hit replaces the field and releases the previous slot. |
| `vm.c:vm_run_ex/CASE(ITER_NEXT)` | guarded | S9-K1-C: a proven SMI position is overwritten in place with its next exact int; a float or heap slot uses the owning writer, preserving raw-bytecode support and releasing the replaced reference (D3) |
| `vm_internal.h:vm_iter_limit` | smi-arm | int snapshot metadata clamps the live length; negative snapshots exhaust and oversized positive snapshots keep the live length (R1.3) (D1) |
| `vm.c:slot_truthy` | smi-arm | an int is truthy when it is not 0; a reserved tag refuses instead of being dereferenced (D1) |
| `vm.c:slot_type_name` | smi-arm | an SMI reached the final `return "num"` by accident. R1.1 adds the explicit SMI arm ("num", (B)) and aborts on a reserved tag (D1 since R1.1) |
| `vm.c:vm_borrow_scan` | guarded | compares heap slots with the result pointer; an SMI is not heap (D2) |
| `vm.c:vm_builtin_name_for` | guarded | skips every non-heap slot (D2) |
| `vm.c:vm_leaf_accessor_exec/OP_ADD|OP_SUB|OP_MUL` | smi-arm | Two SMIs with an SMI result compute in place. Overflow, a result that needs a box, boxed int operands and mixed arithmetic bail before any effect (§4.5) (D1) |
| `vm.c:vm_leaf_accessor_exec/OP_LOCAL_IDX_GET|OP_INDEX_GET` | smi-arm | Borrow through the same checked index resolver as the other tiers. A bad index or nonfinite buffer cell bails before diagnostics (§4.5) (D2) |
| `vm.c:vm_leaf_accessor_exec/OP_LOCAL_DOT_GET` | guarded | a non-pointer target bails (`return 0`); a non-null field is borrowed as its bits, an SMI included (D2) |
| `vm_internal.h:vm_local_is_null` | guarded | exact null test (D3) |
| `vm_internal.h:vm_local_lift` | guarded | a non-pointer, non-null slot goes through `slot_to_value` (compile-forced) and is boxed on purpose (D2) |
| `vm.c:vm_run_ex/CASE(BNOT)` | smi-arm | an SMI is inverted in place with `slot_from_int(~slot_smi_val(s))`, exact for every SMI and owning nothing; every other operand goes to `eigs_op_unary` (#2512) (D1) |
| `vm.c:vm_run_ex/CASE(DESTRUCTURE_UNPACK)` | guarded | a non-pointer source takes the error path, which names the type through `slot_type_name` (D2) |
| `vm.c:vm_run_ex/CASE(DISPATCH)` | smi-arm | an int key is its exact value; a key outside C `int` raises `index_range` under main #1849/#2032, after N5's exact int64 check; the result returns through `slot_bridge_unwrap` (D1) |
| `vm.c:vm_run_ex/CASE(DOT_GET)` | guarded | exact null test of a field (D3) |
| `vm.c:vm_run_ex/CASE(INT_CONST)` | not-a-classifier | int literal producer: a constant in the SMI range is emitted through `slot_from_int`; an out-of-range int borrows its constant-pool box into the stack with an owned reference (R1.3) (D3) |
| `vm.c:vm_run_ex/CASE(LOCAL_IDX_DOT_GET)` | guarded | exact null test of a field (D3) |
| `vm.c:vm_run_ex/CASE(NEG)` | smi-arm | a float or an int other than INT64_MIN is negated inline; INT64_MIN and non-numbers go to `eigs_op_unary`, where INT64_MIN raises value (R1.3) (D1) |
| `vm.c:vm_run_ex/CASE(SLICE_GET)` | guarded | as DESTRUCTURE_UNPACK (D2) |
| `vm_internal.h:vm_slot_lift` | smi-arm | an SMI is boxed through `slot_to_value`; a reserved tag refuses (R1.3) (D1) |
| `vm.c:vm_slot_query_lock` | guarded | only a pointer slot can name the module-namespace dict whose authoritative environment is synchronized before the observer hold; immediates need no namespace refresh (D2) |
| `vm.c:vm_slot_query_view_locked` | guarded | as `observer_entropy_now`: a bool or a non-number pointer is sampled; a number (SMI, double or boxed int) keeps the entropy recorded at assignment (D2) |
| `vm.c:vm_slot_value_opaque_locked` | guarded | only a pointer can be a fn or builtin; an SMI answers "not opaque", which is right (D2) |
| `vm_internal.h:vm_store_cached_slot` | guarded | single-threaded immediate-to-immediate stores preserve the whole slot, including SMI bits. Other writes retain the shared name writer (D3) |
| `vm_internal.h:vm_store_local_slot` | guarded | immediate pairs need no reference transfer. Only float assignments can overwrite an exclusive float box in place (D1) |
| `vm.c:eigs_op_binary` | smi-arm | exported generic binary operations preserve exact integers, bitwise operands and mixed comparison (D1) |
| `vm.c:eigs_op_unary` | smi-arm | exported negation and complement handle exact integers; truthiness handles every slot kind (D1) |
<!-- slot-table:end -->

### 2.6 The accessor API after round 1 (Alt 1R)

```
/* slots (R1.1: readers and the SMI encoding; no int VALUE can exist yet) */
int      slot_is_f64(EigsSlot);     /* high16 < 0xFFF8 */
int      slot_is_smi(EigsSlot);     /* high16 == 0xFFFA */
int      slot_is_int(EigsSlot);     /* SMI or heap VAL_INT */
int      slot_is_number(EigsSlot);  /* f64 or int */
EigsSlot slot_from_f64(double);     /* the ONE double writer; round 2: canonical NaN */
EigsSlot slot_from_int(int64_t);    /* the ONE int writer: SMI in range, else a box.
                                       Until R1.3 its only callers convert an
                                       existing VAL_INT (§8, the int-source check);
                                       R1.1's box arm is eigs_int_unwired */
void     eigs_slot_refuse(const char *, EigsSlot);  /* R1.1: a broken contract */
void     eigs_int_unwired(const char *, uint64_t);  /* R1.1; R1.3 deletes it (2.5) */
int      slot_f64_value(EigsSlot, double *);   /* an immediate double or a VAL_FLOAT
                                                  box; 0 for anything else, ints
                                                  included. Replaces slot_as_double. */
int      slot_int_value(EigsSlot, int64_t *);  /* an SMI or a VAL_INT box */
#define  SLOT_F64_RAW(s)            /* was SLOT_NUM_RAW */

/* Values (R1.2a; make_int lands in R1.3, the first int producer) */
Value   *make_float(double);   Value *make_float_permanent(double);
Value   *make_int(int64_t);
#define  VAL_F64_RAW(v)             /* member f64_; were VAL_NUM_RAW and num_ */
#define  VAL_F64_OFFSET             /* was VAL_NUM_OFFSET (the JIT's fixed-offset load) */
#define  VAL_I64_RAW(v)             /* member i64_ of a VAL_INT */

/* the final readers, which replace the bridge in R1.6 (§2.7) */
EigsNum  eigs_number_arg(const Value *, const char *who); /* int-preserving */
double   eigs_float_arg(const Value *, const char *who);  /* float-producing: int converts */
int64_t  eigs_int_arg(const Value *, const char *who);    /* int-requiring: N5 exact rule */
int      eigs_int_arg_range(const Value *, int64_t lo, int64_t hi,
                            int64_t *out, const char *who);  /* N5, then the C range */
uint8_t  eigs_byte_arg(const Value *, const char *who);   /* Q1: N5, then 0..255 */
/* buffer elements (buffer_read_num renamed in R1.6; every site re-decided) */
double   buffer_read_f64(const Value *buf, int64_t i);   /* data: an f64 element (Q2) */
int      buffer_byte_at(const Value *buf, int64_t i, uint8_t *out, const char *who);
                                    /* a byte value: N5, then 0..255 (Q1) */
int      buffer_index_at(const Value *buf, int64_t i, int64_t *out, const char *who);
                                    /* an index: N5 (gather, scatter_add) */
/* the container f64/int helpers (R1.6): list_set_f64, list_append_f64,
   list_get_f64, dict_value_set_f64, ... and their _int twins (were *_num) */

/* Q7 (decided): continuous parameters, by the quantity they represent */
int      eigs_geom_shape(const Value *args, int first, EigsShapeKind kind,
                         const EigsRect *drawable, EigsShape *out, const char *who);
int      eigs_bounded_arg(const Value *, double lo, double hi, int *out, const char *who);
int      eigs_magnitude_arg(const Value *, int64_t lo, int64_t hi, int64_t *out,
                            const char *who);

/* literals (R1.3) */
OP_INT_ZERO, OP_INT_ONE, OP_INT_CONST   /* appended to OpCode; §2.7 */
/* AST literal payload `num` and the token's `num_val` become an EigsNum */
```

Each `_arg` reader also has the list, slot and optional forms of today's
checked accessors.

**The Q7 readers** (decided in
[#1758 comment 6174302316](https://github.com/InauguralSystems/EigenScript/issues/1758#issuecomment-6174302316);
the builtin table's `q7` column, §6, names each builtin's classes):
- **Geometry** (coordinates and sizes): clip the WHOLE shape in float
  space against the drawable area, then round to nearest. A per-argument
  reader cannot do that: saturating each endpoint of
  `gfx_rect of [-3e9, 0, 6e9, 10]` separately covers half the screen
  instead of all of it, so the reader takes the shape. `eigs_geom_shape`
  reads all of a shape's numbers as doubles (a non-finite one raises
  `value`, N13), then clips by kind and only then converts:
  - `POINT` (x, y): outside the drawable rect, the shape is empty;
  - `RECT` (x, y, w, h; also the clip rect, the framebuffer's destination
    `dx, dy, w*scale, h*scale`, and a glyph cell of `gfx_text`): intersect
    with the drawable rect in float space; an empty intersection draws
    nothing;
  - `LINE` (x1, y1, x2, y2): Liang-Barsky clipping of the segment in float
    space, so the visible part keeps its slope;
  - `CIRCLE` (cx, cy, r) and `RRECT` (x, y, w, h, r): reject when the
    bounding box misses the drawable rect; otherwise clamp the span loop to
    the drawable rows and columns before converting, so a radius of `3e9`
    costs the visible rows, not 6e9 iterations;
  - every surviving coordinate is then rounded half away from zero (Q4's
    rule) into a C `int`, which the clip guarantees holds it.
  `EigsShape.empty` tells the caller to draw nothing; that is the only
  outcome a finite out-of-range shape has. The implementation retains the original
  continuous coordinates beside clipped integer bounds for curved spans and
  framebuffer source mapping; intermediate edge arithmetic must not overflow
  merely because finite coordinates extend beyond the drawable area. The line
  reader retains exact binary64 product sums through clip-edge and half-tie
  decisions, without relying on a wider host long-double format.
- **Bounded** (colour channels, gain, volume, PCM samples): clamp to the
  domain, then round (`eigs_bounded_arg`); a NaN raises `value` (N13).
- **Magnitude** (durations, sleeps, timeouts, sample counts, window sizes, a
  measurement's scale): round, and raise `value` naming the builtin when the
  result does not fit what the C call can honour (`eigs_magnitude_arg`).

### 2.6a Stored non-finite buffers (R1.6z-D1)

Buffer equality compares the stored doubles element by element with C `==`
and requires equal counts. NaN equals nothing, including itself; +inf equals
only +inf, -inf only -inf, and -0.0 equals +0.0. Equality is total: it never
raises and never writes math flags, in either strict mode. Buffers stay out
of the identity shortcut (#1417). This applies N2/N11 scalar equality to
unboxed elements and avoids fabricated finite answers (Principles §2).

Measured prior art in the ruling: Python `array.array('d')` and `memoryview`
compare a NaN-containing buffer unequal to itself, matching NumPy
`array_equal` with its default `equal_nan=False`. Python list identity
shortcuts are deliberately rejected. Refusal would make equality partial;
bit comparison would incorrectly distinguish signed zeros.

**R1.6z-D2 (ruling #1758 comment 6385903088): structural all the way down.**
A list or dict compared with itself is equal exactly when every element pair
it reaches is equal. A container reaching a NaN-holding buffer is unequal to
itself, including through nested or cyclic containers. This also governs
`!=`, `list_contains` and `list_index_of`. Measured prior art in D2:

| language | `l == l`, `l = [nan-buffer]` | `d == d` | `a == a` (buffer) |
|---|---|---|---|
| Python 3 (`array('d')` in a list/dict) | `True` | `True` | `False` |
| Rust std (`Vec<Vec<f64>>`, `HashMap`) | `false` | `false` | `false` |

Python's element identity shortcut produces the inconsistency rejected here
(Principles §2); Rust's `PartialEq` is consistent. Identity remains a fast
path only after a visited-set scan proves no reachable non-reflexive element.
Before R2.2 that element is a NaN-holding buffer; R2.2 extends the predicate to
NaN floats. The scan is linear in distinct containers and their stored edges
and elements, terminates on cycles, never raises and never writes
`g_math_flags`. Distinct containers retain today's pairwise traversal and
the #1665 depth cap unchanged. `N11.container-self-equal-ieee` pre-registers
the structural cases and a 40-level `[x, x]` finite-buffer DAG cost witness.

R1.6z-D1 originally made the public C getter `eigs_value_buffer_get` return
the stored double exactly, including NaN payloads. **R2.4 explicitly amends
the NaN part of that boundary contract:** every public C double input/output
uses the single `slot_from_f64` writer, so NaNs become the canonical quiet
NaN in either direction. Infinities, negative zero, subnormals and all other
non-NaN bits remain exact. Valid reads/writes never raise or write math flags;
getters do not rewrite underlying raw buffer or boxed-value storage. Raw
program payload access remains available as int64 through `buf_get_bits`
and `buf_set_bits` (R24-1). Wrong-type and out-of-range reports keep the
separately decided API contract. The four direct double crossings and the
actual opaque-handle/callback paths are covered by `tests/phase2/embed_nan.c`.

**R1.6d-D1 amended by #2444.** Reading or writing a double transports it.
VM index dispatch, local and leaf accessors, JIT helpers, iteration, `get_at`,
`buf_get` and scalar `gather` read through `buffer_read_f64`. An all-ones
exponent can still take the JIT helper path. The returned slot canonicalizes
NaNs. Neither the read nor IEEE equality traps or sets arithmetic flags.

The following table covers the numeric reader inventory, including helpers
reached indirectly. Each rule concerns the named positions. Integer indices,
dimensions, bounds, byte values and counts always use checked conversion.
Pass-through accepts infinities and NaNs in every mode. Arithmetic accepts
them as operands and raises on a non-finite result only with `EIGS_STRICT=1`.
Conversion requires a finite number in every mode.

| Builtins | Position | Rule |
|---|---|---|
| `abs`, `acos`, `asin`, `atan`, `ceil`, `cos`, `exp`, `expm1`, `floor`, `fround`, `leaky_relu`, `log`, `log1p`, `log2`, `log10`, `log_softmax`, `negative`, `relu`, `round`, `sin`, `softmax`, `sqrt`, `tan` | number or tensor elements | Arithmetic |
| `add`, `atan2`, `divide`, `dot`, `matmul`, `matmul_at`, `matmul_bt`, `multiply`, `pow`, `subtract`, `buf_dot` | left operand | Arithmetic |
| `add`, `atan2`, `divide`, `dot`, `matmul`, `matmul_at`, `matmul_bt`, `multiply`, `pow`, `subtract`, `buf_dot` | right operand | Arithmetic |
| `mean`, `norm`, `sum`, `buf_peak`, `buf_resample_linear` | input cells | Arithmetic |
| `min`, `max`, `sort`, `sort_by`, `num_copy`, `f64_bits` | numbers or comparison keys | Pass-through |
| `buf_get`, `get_at`, `gather`, `buf_get_bits` | selected cells or raw bits | Pass-through |
| `buf_set`, `set_at`, `buf_fill`, `buf_from_list`, `copy_into`, `stream_write`, `tensor_save`, `tensor_load`, `reshape`, `buf_copy`, `buf_deinterleave` | stored or copied doubles | Pass-through |
| `buf_get`, `buf_get_bits`, `buf_set`, `get_at`, `set_at`, `gather`, `scatter_add` | indices | Conversion |
| `buf_mix`, `buf_scale_range`, `buf_dot`, `buf_peak`, `buf_fill`, `buf_copy`, `copy_into` | offsets and lengths | Conversion |
| `buf_mix` | source cells | Arithmetic |
| `buf_mix`, `buf_scale_range`, `scatter_add` | destination cells | Arithmetic |
| `buf_mix`, `buf_scale_range` | gain | Conversion |
| `scatter_add` | increments | Arithmetic |
| `sgd_update`, `sgd_update_rows`, `sgd_update_cols`, `numerical_grad`, `numerical_grad_rows`, `numerical_grad_cols` | selected parameters | Arithmetic |
| `sgd_update`, `sgd_update_rows`, `sgd_update_cols` | gradient cells | Arithmetic |
| `sgd_update`, `sgd_update_rows`, `sgd_update_cols` | learning rate | Conversion |
| `numerical_grad`, `numerical_grad_rows`, `numerical_grad_cols` | step | Conversion |
| `numerical_grad`, `numerical_grad_rows`, `numerical_grad_cols` | callback loss | Conversion |
| `sgd_update_rows`, `sgd_update_cols`, `numerical_grad_rows`, `numerical_grad_cols` | row or column indices | Conversion |
| `audio_envelope`, `audio_gain`, `audio_mix`, `audio_play`, `audio_play_loop`, `audio_stream_push`, `buf_to_pcm16le` | samples | Conversion |
| `audio_gain`, `audio_music_volume`, `audio_volume`, `audio_envelope`, `audio_noise`, `audio_saw`, `audio_sine`, `audio_square`, `audio_sweep` | gain, volume or envelope parameters | Conversion |
| `audio_noise`, `audio_saw`, `audio_sine`, `audio_square`, `audio_sweep` | duration or frequency | Conversion |
| `buf_from_pcm16le`, `f64_from_bytes`, `inflate`, `net_send`, `ppu_render_frame`, `str_from_bytes`, `write_bytes`, `gfx_fb` | encoded input bytes | Conversion |
| `f64_from_bytes` | decoded result | Arithmetic |
| `f64_to_bytes` | number to encode | Conversion |
| `db_execute`, `db_query_json`, `db_query_value`, `json_build`, `json_path`, `json_encode`, `store_put` | encoded numeric values | Conversion |
| `store_get`, `store_query` | record identifiers or numeric query fields | Conversion |
| `gfx_circle`, `gfx_clear`, `gfx_clip`, `gfx_fb`, `gfx_font_open`, `gfx_line`, `gfx_open`, `gfx_point`, `gfx_polygon`, `gfx_read`, `gfx_rect`, `gfx_rrect`, `gfx_text`, `gfx_text_height`, `gfx_text_ink`, `gfx_text_width` | geometry, size and drawing parameters | Conversion |
| `exec_capture`, `gfx_delay`, `http_fetch`, `net_accept`, `net_dial`, `net_recv`, `recv_timeout`, `task_sleep`, `usleep` | time or size limits | Conversion |
| `channel`, `dispatch`, `record_history` | capacity, selector or history setting | Conversion |
| `nearest_in_range`, `nearest_in_range_all` | positions and range | Conversion |
| `random_normal` | scale | Conversion |
| `random_normal` | generated samples | Arithmetic |
| `shared_incr` | increment | Conversion |
| `shared_incr` | updated value | Arithmetic |

Direct readers follow the same rules. `tensor_to_flat`, shaped gather,
slices, channel clones, reshape, buffer copies, deinterleave and binary
tensor I/O copy doubles. Raw buffer copies preserve payload bits. Boxing
a double in a list or returning it through the embed getter canonicalizes
NaNs. The VM store, its helper, the embed setter and the list-to-buffer
path accept IEEE values. The bit accessors preserve the entire word.

Reductions read cells directly or through recursive flattening. The unary,
element-wise, matrix and softmax kernels, the resampler, scatter, SGD and
finite differences compute on the stored doubles. Mixed operations first
materialize the equivalent list. Strict updates check results before writes.
Repeated indices, repeated parameter rows, gradient rows shared with parameters,
scatter from the destination and overlapping mix windows can observe earlier
writes. A gradient callback sees a temporary perturbation which is restored
before returning or propagating an error.

`buffer_conversion_f64` keeps the strict NaN diagnostic and INVALID flag
for PCM, audio and the index and byte readers, including byte writers and
network, graphics and codec inputs. JSON and store encoding keep their own
finite checks.

### 2.7 Every meaning change coincides with a token change

Round 0's order changed meanings with no token change: R1.1 widened
`slot_as_double` with an SMI arm, and R1.3 re-meant `OP_NUM_ZERO`/`OP_NUM_ONE`
as ints. Neither produces a compile error, so a missed caller or a missed
executor (the critic found the leaf evaluator's `OP_NUM_ZERO`/`OP_NUM_ONE`
arms, vm.c:1872-1877) would keep compiling with the old meaning. Round 2's
order had a second flaw the critic found: R1.2 deleted the builtin readers
(a compile error) while claiming to preserve behaviour, and R1.6 then changed
about 114 builtin rows with no token event at all.

The rule: **a meaning change lands in the same commit as the token change
that stops every affected site**, or it is listed below with the reason no
token exists and the gate that catches a miss instead.

**The bridge.** The builtin-facing readers and producers are kept, under
their current names, until R1.6, and they are the bridge: `eigs_num_arg` and
its family, `buf_num_arg`, `make_num`/`make_num_permanent`, the container
`*_num` helpers, `finite_num_to_byte`, `buffer_read_byte` and
`buffer_read_num`. Through R1.5 they keep exactly today's meaning: a number
read is a double (an int converts, as every number already is on the tag), a
number produced is a float. R1.6 deletes the bridge, so every builtin site
stops compiling in the commit that gives it its §6 semantics. R1.2 changes no reachable builtin behaviour: no int exists yet. Its exact
sort and JSON text reader arms are the explicit exceptions to the bridge
policy below; they retain final int semantics instead of converting to double.

| commit | meaning change | token change in that commit | a missed site |
|---|---|---|---|
| R1.1 | a slot may hold an SMI (no producer yet) | `slot_is_num` -> `slot_is_f64`, `SLOT_NUM_RAW` -> `SLOT_F64_RAW`, `slot_from_num` -> `slot_from_f64`; `slot_is_numeric` and **`slot_as_double`** deleted | compile error: 223 sites first forced here (§2.3a), the 58 D1 classifiers among them |
| R1.1 | a slot classifier without a number test meets an SMI | none can exist (they name no number token) | the derived D2/D3 table (§2.5): `refuse` entries abort, `smi-arm` entries answer; the inventory fails on an unreviewed entry |
| R1.2a | a Value number may be an int (`VAL_INT`; no producer yet) | `VAL_NUM` -> `VAL_FLOAT`, `num_` -> `f64_`, `VAL_NUM_RAW`/`VAL_NUM_OFFSET` renamed; `VAL_INT` appended, so `-Werror=switch` stops every default-less ValType switch; the one `default:` (builtins.c:998) removed in the same commit | compile error: 464 sites first forced here. Each forced site gets its final int arm, live from R1.3; a builtin's number test admits an int and reads it through the bridge |
| R1.3 | **the first int values**: int literals, and int arithmetic on them | the AST payload `num` and the token's `num_val` become an `EigsNum`; **new opcodes `OP_INT_ZERO`, `OP_INT_ONE`, `OP_INT_CONST`, appended** (the opcode-ABI rule; no `EIGS_BYTECODE_ABI` bump); `make_int` introduced; `eigs_int_unwired` deleted (the R1.1 placeholders, 2.5) | compile error at the 11 payload sites, at each `eigs_int_unwired` caller, and the four exhaustive OpCode switches (`op_name` chunk.c:337, `op_verify_operands` chunk.c:466, `op_verify_stack_effect` chunk.c:615, `op_stack_effect` compiler.c:305; `tools/obs_marker_check.sh` requires each new enumerator's `/*obs:NONE*/`); the JIT and leaf scanners refuse an opcode they do not know (their `default:`); the interpreter's dispatch table is the one executor the compiler cannot check, and a missing entry is a NULL jump that crashes the first int-literal row (loud) |
| R1.3 | `OP_NUM_ZERO`, `OP_NUM_ONE`, `OP_CONST` | **no meaning change**: they keep their float meaning in all three executors (interpreter vm.c:3257, JIT emitter jit.c:2797, leaf evaluator vm.c:1872); an int is never an `OP_CONST` operand | n/a |
| R1.4 | `//` | `OP_IDIV` appended, `TOK_SLASH_SLASH` appended (and `//=`, Q6) | compile error at the exhaustive switches |
| R1.6 | **every builtin's §6 semantics** (N5 raises, int results, Q1 byte and Q7 continuous readers, the index readers of `gather`/`scatter_add`) | **the bridge is deleted** (21 tokens, §2.3a) | compile error: 743 sites first forced here; the per-builtin behaviour table (§9.4) checks every row's result against §6, on the tag and the branch |
| R1.8 | the embed API gains ints | `eigs_value_new_int`, `eigs_value_as_int`, `eigs_value_is_int` added; `eigs_value_as_num` keeps its name **by decision** (Q3: it converts, like `lua_tonumber`) | the embed gate row (MAP `gate.N7.embed-int`) |
| R2.2 | NaN and inf become reachable | `num_guard`, `num_guard_named`, `EIGS_NUM_MAX` deleted | compile error: 47 sites first forced here (the rest of the clamp's 74 sites were forced earlier) |

**The meaning changes that cannot carry a token**, each with the gate that
catches a miss:
- **R1.3, the int arms written in R1.1 and R1.2 go live.** They were forced
  then and written with their final semantics while no int could reach them.
  Gate: R1.3's 44 MAP rows and the C slot test; and the int-source check
  (§8) proves nothing before R1.3 could produce an int, so nothing earlier
  could have exercised an unfinished arm. The R1.1 arms that could not be
  final (`unwired`, 2.5) are token-forced instead: R1.3 deletes
  `eigs_int_unwired`. Since the R1.1 fix round the four operator arms that
  raised a type error for an SMI (`NUM_CMP`, `INT_BINOP_R`, `NEG`, `BNOT`)
  are among them.
- **R1.3, the tape parser.** `parse_value_p` (trace.c:2284) reads digits as
  an int from v7 on; the version bump refuses an older tape. Gate: the T1
  rows (`T1.twice-int`, `T1.v6-refused`).
- **R1.3, the leaf evaluator vs the generic path.** The leaf has no frame and
  no `OP_LINE`, so nothing marks it when the generic path's semantics change.
  Gate: the `trace` tier of §9.2, which runs every row with the leaf off and
  requires byte-identical output.
- **R1.4 `%` and R1.5 the shift rules.** Each has one live executor in round
  1: the interpreter (`CASE(MOD)`, `INT_BINOP_R`). The JIT scanner refuses
  MOD and the bitwise ops from R1.3, the leaf admits neither, and nothing
  folds constants (checked: the compiler and parser evaluate no operator at
  compile time). Gate: the N4 and N8 rows, including their `F` shapes.
- **R1.7, the float text.** N6 changes `eigs_num_text`, the one shared
  float formatter, and in the same commit the writers that format a float on
  their own: the JSON encoder, `store_json_encode` and `db_build_query`
  (#1762), and trace.c's `%.17g` writers (2817, 2836, 2950). (The decoders'
  int kinds for integer text, `json_decode`, `json_path`, `store_query`,
  `db_query_value` and `num of`, land in R1.6, where deleting `make_num`
  forces them.) Gate: one row per writer (`N6.*`, `N14.encode-kinds`,
  `N14.store-exact-digits`, `gate.N14.db-param-exact`, `T1.twice-float`).
- **R2.2, consumers that assumed a finite double.** No token marks code that
  merely receives a NaN or an inf once the clamp is gone:
  - `values_equal_impl`'s identity shortcut (`if (a == b && ...) return
    1;`) would call a NaN box equal to itself. No program path reaches it
    with one float box on both sides today (EQ compares two floats in its
    fast path, and container comparisons pass fresh element views; read,
    not probed, since no NaN exists yet), so R2.2 excludes floats from the
    shortcut as #1417 excluded buffers, and extends the container reflexivity
    scan to NaN floats (see §2.6a, R1.6z-D1/D2). The C slot test calls it with
    one NaN box on both sides;
  - C casts of a double to an integer type (undefined on NaN or inf): every
    builtin argument goes through a §2.6 reader, which refuses a non-finite
    value (N13); the internal casts left are the #1746 residue (R2.6);
    **2026-11-20 (#2444, step one):** Scalar math, its existing list forms and
    list `sum`/`mean`/`norm` now use arithmetic readers that accept non-finite
    values. Step two extends this to buffers (§2.6a). Only conversions retain N13.
  - the sort comparators and `min`/`max` (Q8, decided): `sort` and `sort_by`
    order floats by IEEE 754 `totalOrder`, the canonical NaN after +inf;
    `min` and `max` propagate NaN. Gate: `N11.sort-total-order`,
    `N11.min-max-nan`.

---

## 3. Measured prototype

**Question.** What does an SMI arm cost in the VM's ADD fast path, in which
order, and does inline SMI beat boxing every int?

**Probe.** A 155-line standalone C file
(`/tmp/claude-1000/.../p2r0/bench/p2bench.c`, not committed). It mirrors
`ARITH_FAST` (vm.c:3290) on a two-slot stack. Each variant is one `noinline`
handler; the accumulator round-trips through memory as on the VM stack. It
is built with the runtime's flags: `-O2 -fstack-protector-strong
-D_FORTIFY_SOURCE=2 -fPIE`, gcc 13.3. All nine runs agree on the checksum
(2984375 at 1e6 iterations).

**Instrument.** `perf` is unavailable (perf_event_paranoid=4). Instruction
counts come from callgrind at 1e6 and 2e6 iterations. The difference divided
by 1e6 cancels startup cost, and both runs scale exactly, so the counts are
deterministic. Wall time is the interleaved median of 7 runs at 2e7
iterations. The box (Celeron N3350) carried load 1.2-3.8 from another job,
so read wall time as secondary.

| variant | data | Ir/op | wall median ns/op |
|---|---|---:|---:|
| A: today, double-only + `num_guard` | float | **38** | 8.38 |
| B: float first, then SMI (range check) | float | 40 (+2) | 8.88 |
| C: SMI first, then float | float | 44 (+6) | 10.17 |
| D: float first, SMI via shifted add + overflow flag | float | 40 (+2) | 9.04 |
| E: no SMI, every int a boxed int64 (freelist hit) | float | 49 (+11: harness prologue, see below) | 8.76 |
| B | int | 50 | 10.97 |
| C | int | **42** | 10.46 |
| D | int | **44** | 10.45 |
| E | int | **77** | 17.24 |

**Reading the disassembly.**
- B's +2 on floats is two register copies the compiler keeps live for the
  SMI arm (`movq %xmm0,%rdx; mov %rdx,%rcx`). That is a real cost of sharing
  the operand bits.
- E's +11 on floats is four callee-saved push/pop pairs in the per-variant
  function prologue. That is an artifact of the harness: in the VM the
  handler is inside `vm_run_ex`, which saves those registers once per call.

**What it decides.**
1. **Check order: float first.** It costs the float path +2 Ir (5% of the
   isolated op). SMI-first costs floats +6. Float-first keeps every existing
   float program within 2 Ir per arithmetic op.
   R5 revisited this order in the full VM. In the
   [hosted comparison](https://github.com/InauguralSystems/EigenScript/actions/runs/49042495983)
   the SMI pair check first lowered interpreter instruction counts on all
   eight workloads tested, including `scalar_loop` (52,777,209 to 45,377,209)
   and `unobserved_armed_loop` (1,002,538,286 to 960,538,298).
   The interpreter now uses that order and shares the checked integer writer.
2. **Overflow check: the shifted add (D)** is 6 Ir cheaper on the int path
   than a range check on the sum (B). Put both payloads in the top 48 bits
   and let the hardware overflow flag fire exactly when the sum leaves 48
   bits. This is a round-5 fast-path choice, recorded here because it
   decides the int arm's shape.
3. **Inline SMI against boxing every int: +33 Ir (+75%) and +65% wall per
   add for boxing, even when every allocation hits a freelist.** This
   confirms #1758's SMI tag decision with a number.

**Scale.** The real interpreter spends 685 Ir per iteration of `loop while i
< N: i is i + 1` (callgrind on the existing main binary, `EIGS_JIT_OFF=1`,
1e5 against 2e5 iterations: 69,804,271 and 138,304,271). The SMI arm's +2
on the float path is 0.3% of that.

**What it does not decide.** Alt 1R against Alt 2. Their slot cost is
identical, and at the Value level the difference is one compare against two.
The choice rests on §2.3, not on speed.

**A measured risk it exposes.** The same loop under the default JIT costs 402
Ir per iteration (42,924,355 against 83,124,355; `[jit] compiled=1`). After
N1, `i` is an int: the JIT scanner stops at the new `OP_INT_ONE` (§2.7), and
the LT and ADD guards bail on the SMI (§4). Expect at least the
interpreter's 685 (+70%) on int loops until round 5's fast paths.

The leaf evaluator (#366, §4.5) loses int helpers the same way: an int
literal makes its scanner refuse the chunk, and an int argument bails at the
first arithmetic or index op. `define inc(x) as: return x + 1` then takes the
generic call, the round trip #366 measured at about 200 ns per call
(vm.c:1836-1842), until round 5 gives the leaf int arms.

The CodSpeed lane's two-sided Ir gate (#1220) will fire on its JIT-tier
targets with int loops: `scalar_loop`, `bench_perf`, `bench_dmg_shape`,
`bench_idxset` and the real DMG `cpu_instrs` row (codspeed.yml). The lane's
own measurement bounds the size: "JIT removes 48% of the instructions on
bench_dmg_shape, 11.8% on DMG itself" (codspeed.yml:65-67). Losing the JIT
on int code costs up to about 1.9x Ir there, and about 1.13x on DMG. That
must be accepted up front, not discovered.

---

## 4. The JIT and the leaf evaluator

Three evaluators compute numbers: the interpreter (`vm_run_ex`), the JIT
(`jit_compile_to_thunk`, admitted by `jit_supported_prefix`) and the leaf
evaluator (`vm_leaf_accessor_exec`, admitted by `chunk_scan_leaf_accessor`;
§4.5). The inventory's executor matrix (§1, check 3) lists which of them
implements each opcode.

Round 1 needs correctness by bailing; fast paths are round 5. Every
consuming guard was read for how it treats a slot whose high 16 bits are
`0xFFFA` (SMI), and how it treats a heap slot whose `Value` is a boxed int.
Line numbers are jit.c at `0740af03`.

### 4.1 Consuming guards: all bail on SMI

| guard | the tag-range test | SMI (`0xFFFA`) | boxed int, Alt 1R (`VAL_INT`) |
|---|---|---|---|
| `emit_immediate_num_check_rax/rdx` (1625-1636) | `shr $48; cmp $0xFFF8; jae bail` | 0xFFFA >= 0xFFF8: **bail** | 0xFFFB >= 0xFFF8: **bail** |
| `emit_load_numeric_operand` (2343-2378) | `< 0xFFF8` is a double; `< 0xFFFB` bails (the comment reads "Tag 0xFFF8-0xFFFA (null/bool/SMI-reserved): not numeric"); `>= 0xFFFD` bails; else a heap Value must have `type == VAL_NUM && refcount >= 2` | **bail** | type is `VAL_INT`, not `VAL_NUM`: **bail** |
| `emit_jump_unless_bool_rax` (1911-1916) | `cmp $0xFFF9; jnz` | not a bool, falls to the num check: **bail** | not a bool: **bail** |
| `emit_dict_cache_probe` (2172-2185) | `cmp $0xFFFB; jne slow` | **slow path** (helper) | heap, then type `!= VAL_DICT`: **slow** |
| `OP_SET_LOCAL` in-place branch (3410-3475) | TOS `>= 0xFFF8` goes to the generic swap; the old slot must be a heap `VAL_NUM` with rc 1 | TOS SMI: **generic swap** (correct) | old slot `VAL_INT`: **generic swap** |
| `OP_INDEX_SET` inline (4067-4130) | index and value use `emit_immediate_num_check_*`; target `== 0xFFFB && type == VAL_BUFFER` | **helper** (C, the interpreter's semantics) | **helper** |
| `OP_LOCAL_DOT_GET` inline (3108-3170) | the field uses `emit_immediate_num_check_rax` | **helper** | **helper** |

The refcount paths treat an SMI as an immediate, which is correct (it has no
refcount):
- `emit_conditional_incref_rax` (1279) and `emit_conditional_decref_rsi_hook`
  (2028) test `cmp $0xFFFB; jb skip`, and 0xFFFA < 0xFFFB.
- The binop commit's OR-of-tags exit (2391, 2421) already lists "bool|smi
  tags OR-ing up to 0xFFFB" as taking the per-slot path, which handles every
  tag.

The opcodes that consume through these guards are:
- ADD, SUB, MUL, DIV, MOD, EQ, NE, LT, GT, LE and GE through
  `emit_load_numeric_operand`;
- BAND, BOR, BXOR, SHL, SHR, NEG, NOT, BNOT and JUMP_IF_* through
  `emit_immediate_num_check_*`.

ITER_NEXT, INDEX_GET and LOCAL_IDX_GET are C helper calls (`jit_helper_*` in
vm.c). They are migrated with the C code, and the inventory counts their
sites (for example `jit_helper_index_get` 17).

**Finding: no consuming guard reads SMI tag bits as a double.** Under Alt 2
three would misread a boxed int (§2.3). Under Alt 1R none does.

### 4.2 Producer emitters: these do not bail

The emitter writes bits directly, so a guard cannot protect these. Round 0
re-meant two of them; round 2 changes none of their meanings, so none can be
missed (§2.7):

| emitter | today | round 1 |
|---|---|---|
| `OP_NUM_ZERO`/`OP_NUM_ONE` (2797-2814) | pushes the double bits of 0.0 and 1.0 | **Unchanged: they keep meaning float 0.0 and 1.0** in all three executors (this emitter, the interpreter vm.c:3257, the leaf vm.c:1872-1877). Today the compiler (compiler.c:2073-2074) emits them for any literal `== 0.0` or `== 1.0`, so `0` and `0.0` share an opcode; from R1.3 the compiler emits them only for a float literal, and `0`/`1` become the new `OP_INT_ZERO`/`OP_INT_ONE`. |
| `OP_CONST` (2816-2838) | `VAL_NUM`: the bits of `num_`; else pushes a `TAG_HEAP` pointer plus an incref | **Unchanged**: an int is never an `OP_CONST` operand. Its `VAL_NUM` test is renamed `VAL_FLOAT` (forced), and `last_imm` (4375) stays 1 exactly for a float constant. |
| `OP_INT_ZERO`/`OP_INT_ONE`/`OP_INT_CONST` (new, R1.3) | none | **Refused by the scanner** (its `default:`), so an int literal ends the compiled prefix and runs interpreted. Round 5 emits them: SMI bits computed by `slot_from_int` at compile time, or a `TAG_HEAP` box for an int64 outside the SMI range; `last_imm` is then 1 exactly when the bits are immediate (the jit skill's lockstep rule). |
| BAND/BOR/BXOR/SHL/SHR (3716-3768), BNOT (3819-3830) | double operands, cvttsd2si, op, cvtsi2sd: a **double** result | N8 makes bitwise results ints. Round 1: **the scanner refuses these opcodes** (the op interprets) until round 5 emits SMI results. |
| MOD (3511-3585) | `call fmod`, which truncates toward zero | N4 makes `%` floor modulo (sign of the divisor), so fmod is wrong for mixed-sign floats (`-7.5 % 2` gives -1.5; Lua gives 0.5). Round 1: **the scanner refuses MOD** (§8 R1.3; the MAP's `N4.fn-floor-mod` witness expects it); round 5 may emit the floor correction. |

In R5 the JIT uses `jit_helper_integer_pair` for MOD, BAND, BOR, BXOR,
SHL and SHR. Both operands and the result must be SMIs, so `last_imm`
remains valid. MOD follows the divisor's sign and shifts use
`eigs_bit_shift`. A zero divisor or a wide shift result resumes at the
original opcode. BNOT still stops the scanner. The existing float and
boxed operand controls for the binary operators now check runtime guards.

True division converts both SMI operands to binary64 before dividing.
The same helper accepts mixed pairs of an SMI and an immediate float.
Division by zero, non-finite values and underflow to zero resume in the
interpreter for strict errors and math flags. After borrow compensation,
`jit_helper_call` adopts an integer builtin result with `eigs_slot_adopt`.
A small result from `floor` can then serve as both an arithmetic operand and
a buffer index. A wide integer keeps its owned box. The `N8.fn-smi-bitwise`,
`N3.fn-smi-mixed`, `N4.fn-div-float` and `N4.fn-smi-resample` rows check
that a successful call reaches the native return in both JIT tiers.

### 4.3 For round 2 (N11/N12)

R2.1 keeps `max_normal_bits = EIGS_NUM_MAX`: the existing result check clears
the sign bit and bails when the magnitude bits exceed `bits(1e308)`, which
already includes every NaN. Raising this bound to inf's bits belongs to R2.2,
in the same commit that retires the clamp. **RULING R21-1 (2026-11-02)**
supersedes the original R2.1 sequencing on **STOP-R21-1**'s evidence: the bound
alone lets a native `1e308 * 2.0` compare greater than `1e308`, while the
still-guarded interpreter compares false. The experiment changed the bound
and guard together under `EIGS_IEEE`; it did not establish the bound alone.
This sequencing preserves **Determinism is a guarantee with a stated
boundary** (PRINCIPLES §3) and the interpreter as oracle.

The other three experiment changes stay in R2.1:

- NEG gains a NaN bail, because a flipped canonical NaN spells
  `SLOT_NULL_BITS`;
- comparisons gain a `jp` bail;
- CONST canonicalizes a NaN constant.

R2.1 pins the existing result check with a NaN-producing arithmetic fixture
that fails if the check is removed; it remains required when R2.2 raises the
bound. STOP-R21-1's 80-call reproducer is also an ordinary tier-agreement test
(`tests/test_phase2_r21_threshold.sh`): interpreter, default JIT and OSR
threshold 1 must all print `false` in R2.1. R2.2 re-declares all three as
`true` in the same commit as the bound and clamp changes (RULING R21-1).

### 4.4 Round 5 integer execution

On x86-64, the JIT emits integer literals and handles pairs of small
integers inline for addition, subtraction, multiplication and all six
comparisons. Shifting the signed 48-bit payloads left by 16 makes signed
overflow detect exactly when the result leaves the immediate range. For
multiplication only one factor stays scaled.

A result outside that range takes the same helper as a boxed input.
The helper checks int64 arithmetic before touching either slot. If the
result exceeds int64, the interpreter resumes at the operator so it can
raise with the original line. A mixed comparison can convert a small
integer exactly to a double. Large integer comparisons stay with the VM.

The emitter clears `last_imm` after ADD, SUB and MUL because the helper can
produce a box. A following POP must release it (#231). An integer constant
outside the immediate range borrows the chunk's box at compile time and
acquires a reference on each execution. The decision to acquire that
reference also controls the POP optimization.

The standalone smoke tests execute both entry and OSR thunks. Their
integer helper refuses every request, so passing arithmetic controls
require inline code and a refusal exposes the original operand slots.
The numeric suite checks the real helper by counting past 2^53 and
requiring native progress through the loop.

### 4.5 The leaf evaluator (`vm_leaf_accessor_exec`, #366)

**What it is.** `chunk_scan_leaf_accessor` (chunk.c:1072-1134) runs once per
compiled function (compiler.c:2703 and 2767). It flags a chunk `leaf_accessor` when the body is one
side-effect-free expression over the parameters ending in `RETURN`: at most
128 bytes of code, at most 8 parameters, stack depth at most 8, no
defaulted parameters, and only
the 11 opcodes `LINE`, `CONST` (a `VAL_NUM` constant only), `NUM_ZERO`,
`NUM_ONE`, `GET_LOCAL` (a parameter), `LOCAL_DOT_GET`, `INDEX_GET`, `ADD`,
`SUB`, `MUL`, `RETURN`; its `default:` refuses everything else. An
exactly-fed call to such a chunk is then computed by
`vm_leaf_accessor_exec` (vm.c:1856-1971) against the caller's stack, with no
frame, no env, no `OP_LINE` and no dispatch. Its contract: return 1 with the
generic call's stack effect, or return 0 having touched nothing, and the
generic path re-executes.

**Where it runs.** Both call paths try it before the generic call:
`CASE(CALL)` (vm.c:4253) and `jit_helper_call` (vm.c:2503, the JIT's calls).
The gate is `!g_sandbox_active && leaf_accessor && argc == param_count &&
!g_trace_hist`. So it computes `define sq(x) as: return x * x` and
`one of 7` in **every** tier, `EIGS_JIT_OFF=1` included. Probed on the main
binary: 200 calls of a leaf `sq` leave its chunk with no entries at all in
`EIGS_JIT_HOT` under all three tiers (the leaf path never counts an entry;
both generic paths do, vm.c:2617 and vm.c:4353).

**It is off under `EIGS_TRACE`.** `g_trace_hist` is set while recording, so a
recorded run computes every leaf call on the generic path and a live run
computes it in the leaf. Probed: the same program records `sq` with 200
generic entries (`jit yes`, `adv RET`). A recorded run and a live run
therefore execute different evaluators. That is correct only while the two
agree on every value, so it gets a gate: the `trace` tier of §9.2 runs every
row with the leaf off and requires byte-identical output. Round 1 keeps the
leaf off under trace (the tape records every line, and the leaf skips
`OP_LINE`).

**Every arm** (vm.c line, today, round 1):

| arm | today | round 1 |
|---|---|---|
| `LINE` (1863) | skips the operand | unchanged |
| `CONST` (1866) | `slot_from_num(VAL_NUM_RAW(constant))`; the scanner admitted only a `VAL_NUM` constant (chunk.c:1090) | renamed `slot_from_f64(VAL_F64_RAW(...))`; the scanner's test becomes `!= VAL_FLOAT`, so an int constant is refused (it is an `OP_INT_CONST` anyway) |
| `NUM_ZERO` (1872), `NUM_ONE` (1875) | `slot_from_num(0.0)` / `(1.0)` | renamed `slot_from_f64`; **meaning unchanged** (float 0.0/1.0) |
| `OP_INT_ZERO/ONE/CONST` | do not exist | **not admitted**: the scanner's `default:` refuses the chunk, so an int literal sends every call down the generic path. Round 5 adds scanner and evaluator arms together (the inventory requires both directions) |
| `GET_LOCAL` (1878) | borrows the argument slot | unchanged (an SMI argument is a valid slot) |
| `LOCAL_DOT_GET` (1883) | the target must be a pointer to a dict, else bail; a missing field is null; a field is borrowed as its bits | unchanged: an SMI field is borrowed as an SMI (§2.5 row `guarded`) |
| `INDEX_GET` (1907) | the index through `slot_as_double` (an immediate or a boxed `VAL_NUM`) then `vm_index_is_int`; a list element is borrowed; a buffer element is `slot_from_num(buffer_read_num(...))` | `slot_as_double` is deleted (R1.1), so this arm stops compiling. It reads the index with `slot_f64_value` and **bails on an int index**; the buffer element is `slot_from_f64` (Q2: f64 storage), read through `buffer_read_f64` once R1.6 renames `buffer_read_num`. Round 5 adds the SMI index |
| `ADD`/`SUB`/`MUL` (1933) | both operands through `slot_as_double`; `r = a op b`; the underflow flag for MUL (#1079); `slot_from_num(num_guard(r))` | stops compiling (R1.1). Reads with `slot_f64_value` and **bails unless both operands are floats**, so an int or mixed operation runs on the generic path with N2/N3/(A) semantics. Round 5 adds int arms whose overflow bails (never raises inside the leaf: the generic path raises with the caller's line). R2.2 deletes `num_guard` here with the others |
| `RETURN` (1957) | increfs the result, pops args and fn, pushes the result | unchanged (`slot_incref` ignores an SMI) |
| `default` (1966) | unreachable; returns 0 | unchanged |

**Round 5.** The scanner and evaluator now admit `INT_ZERO`, `INT_ONE`,
`INT_CONST` and the fused `LOCAL_IDX_GET` on a parameter. The mini-stack
borrows a large integer literal from its chunk until return. It can resolve
an SMI index or compute an SMI sum, difference or product without allocating.
An out-of-bounds index, mixed arithmetic, a result
that would require a box or an integer overflow sends the whole expression
back to the generic path. Only the generic path can raise at a source line.

**Its witness.** No counter exists for the leaf. The design uses the hot-chunk
table instead of adding one (§9.2): both generic call paths count an entry
and the leaf never does, so "the callee has no entries in the normal run, and
K entries in the leaf-off (`trace`) run" proves that all K calls were
computed by the leaf. Probed on main: `sq` absent with the leaf on, `sq
200` with it off.

---

## 5. N12 and SMI share the NaN space

- **The canonical quiet NaN is `0x7FF8000000000000`**, with the sign bit
  clear, as in #1746 and the `exp-ieee-p1` `SLOT_CANON_NAN`.
- **Every tag has the sign bit set** (high 16 bits `0xFFF8`-`0xFFFF`). The
  SMI tag is `0xFFFA`.
- So canonical NaN (high 16 = `0x7FF8`) and every tag, SMI included, differ
  in bit 63. **They cannot collide.**
- The patterns that *can* collide are NaNs with the sign set and the quiet
  bit set (high 16 `0xFFF8`-`0xFFFF`). This includes x86's default NaN
  `0xFFF8000000000000`, which **is** `SLOT_NULL_BITS`, and any NaN built
  from bytes (`f64_from_bits of 0xFFFA000000000005` spells SMI 5).
- `slot_from_f64` is the single double-to-slot writer, and the JIT bails
  before storing a NaN result, so no such pattern reaches a slot. Every NaN
  is rewritten to `0x7FF8000000000000`. The other negative NaNs (high 16
  `0xFFF0`-`0xFFF7` with a nonzero mantissa: the signalling ones) do not
  collide but are canonicalized too: one NaN.
- `-0.0` (`0x8000...`) and `-inf` (`0xFFF0000000000000`) are below `0xFFF8`,
  so they are ordinary doubles.

**`f64_bits of x`** returns the IEEE bits as an int, exact (int64
reinterpretation, two's complement). Cases:
- for a float held in a slot, the stored bits; for NaN that is always
  `0x7FF8000000000000` = 9221120237041090560, which is outside the SMI
  range, so a boxed int;
- `f64_bits of -0.0` = INT64_MIN (boxed);
- `f64_bits of 1.0` = 4607182418800017408 (boxed).

**`f64_from_bits of i`** builds the double from `i`'s 64 bits. If they spell
a NaN, the result enters a slot as the canonical NaN. Its payload is gone
from the float but still held by the int `i`. So `f64_bits of (f64_from_bits
of i) == i` for every `i` that is not a non-canonical NaN pattern, and
payload fidelity goes through ints (N12: "Ints are never NaN-canonicalized").

**Buffers** hold raw doubles and are not slots, so a buffer element may hold
any payload. R24-2 as amended by #2444 makes ordinary reads (`buf_get`,
indexing, iteration) canonicalize a NaN in the returned slot just like
`f64_from_bits of (buf_get_bits of [b, i])`. Reading it through the new bits accessor (N12: "Buffer
elements are also readable and writable as bits") returns the stored bits
exactly as an int. That is the path the bar critic found missing: payload
`0x7FF0...01` came back canonical through every route on the prototype.

**R24-1 names and argument order.** `buf_get_bits of [buffer, index]`
returns the stored 64 bits as a signed int64 without float conversion.
`buf_set_bits of [buffer, index, bits]` stores those bits verbatim and returns
null, exactly like `buf_set`. Index and argument validation mirror the
corresponding `buf_get`/`buf_set` family; a bit-pattern operand follows N5.
The names and subject-first order follow #1833 and RULING R24-1. Because
the setter returns null, `N12.payload-through-ints` writes the cell first,
then calls the getter on that buffer; its expected output is unchanged.

`f64_bits` accepts either numeric kind, converting an int to float as
`f64_to_bytes` does (Q2), then returns the float representation as an exact
int64. `f64_from_bits` reads its bit-pattern argument by N5: an integral
float may convert exactly to int64; fractional, non-finite or out-of-range
numeric arguments raise `value`, and non-numbers raise `type_mismatch`.
NaN reconstruction uses the single canonical double writer. These are
representation operations, not arithmetic traps, in either strict mode.

---

## 6. Builtin classification

**Classes.** The reference for counterparts is Lua 5.4 (manual §6.7,
`math`; §3.4.1-3.4.3, operators and coercions; §6.4, `string`; §6.6,
`table`).

- **int-preserving:** returns an exact int.
  - Where the inputs are ints: `abs`, `min`, `max`, `sum`, `floor`, `ceil`,
    `round`. These follow §6.7's "integer/float" annotation: "integer
    results for integer arguments". `math.min`/`math.max` return the winning
    argument.
  - Where the result is a count, code or index by definition: `len`,
    `range`, `ord`, `index_of`, handles. These follow Lua's `#` and
    `string.byte`.
  - Rounding (§6.7): "math.ceil, math.floor, and math.modf return an integer
    when the result fits in the range of an integer, or a float otherwise".
    `round` has no Lua counterpart and follows floor and ceil (Q4,
    decided: half away from zero, an int when it fits int64).
- **float-producing:** ints convert to float and the result is a float.
  Examples: Lua's `math.sin`, `sqrt`, `log`, `exp`; `/` and `^`, which
  "always convert integer operands to floats" (§3.4.1); and the float-tensor
  and audio-sample builtins (buffer storage is float).
- **int-requiring:** an argument is integer-valued, so it converts by N5's
  exact rule, then the C type's range: an index, count, size, code, bit
  pattern, byte value, handle, port or seed (Q1, decided: the parameter's
  meaning decides, not the C type). Examples: Lua's string positions,
  `table.insert`/`table.remove` positions, bitwise operands (§3.4.2),
  `math.random(m, n)` bounds, `math.randomseed`, and `string.char`, which
  raises on `65.5` and on `256` (probed, 5.4.9).
- **other:** everything else that takes or returns numbers:
  - formatting (N6);
  - JSON, store and db codecs (N13, N14);
  - parsing (`num`, N10);
  - `type` ((B));
  - continuous parameters (Q1, decided): gfx coordinates and sizes, colour
    channels, durations and audio gain accept an int or a float. Where the
    C API needs an int the value rounds to nearest (half away from zero, as
    `round`), replacing today's truncation toward zero, which gets negative
    coordinates wrong. What a finite value outside the C range does follows
    the quantity (Q7, decided): geometry is clipped as a whole shape in
    float space, a bounded quantity is clamped, a magnitude raises `value`
    (§2.6). (Byte consumers, which truncated and wrapped modulo 256 here in
    round 0, are int-requiring under Q1.)

**Exact readers completed in R1.2.** `sort` and `sort_by` compare int
values and numeric keys exactly, and `json_build` and `json_path` format an
int as exact digits. These final semantics are retained: rounding through
the double bridge would lose information above 2^53 (principle 2, No silent
wrong answers). The sort comparators and `json_build` become reachable with
R1.3's first int literals, so MAP `N2.sort-exact` is R1.3. `json_path`'s
reader is ready too; its parser still starts producing integer values in
R1.6. Float formatting stays on its existing path until R1.7, and the
remaining builtin readers keep the bridge until R1.6.

**The `loss` column.** This records the original inventory tree's risk,
rather than remaining work in R1.2; the completed readers above retain their
historical marks. `LOSS` marks a builtin whose inventoried body reads its
argument through a double accessor, or builds its result from a computed
double, on a path where its class needs an exact int. An int beyond 2^53
would then come out silently wrong if the body were kept and its accessor
re-pointed to int-to-float conversion. Under Alt 1R the old accessors no
longer compile, so every row is revisited anyway; `LOSS` rows are where the
mechanical re-point would be wrong. Builtins that only call the shared
formatter or equality (`print`, `str`, `join`, `list_contains`) are `-`,
because their exactness change happens once, in `eigs_num_text` or
`values_equal_impl`.

Two consequences of the definition, made explicit in design round 2:
- **The Q1 rows are not LOSS.** A byte, a count, a handle, a port or a C
  `int` is range-checked after the exact rule, and every int beyond 2^53 is
  outside every such range, so the double path cannot return a wrong
  in-range value: it raises either way. What WAS lossy beyond 2^53 is the
  modulo-256 wrap the byte consumers did, and Q1 deletes it. Seeds are the
  exception (a seed's range is all of int64), so `seed_random` and
  `task_sched_seed` stay LOSS.
- **A writer that loses digits of a double is LOSS even without ints.**
  `store_put`/`store_update` (the record encoder's `%.15g`) and
  `db_execute`/`db_query_json`/`db_query_value` (the parameter binder's
  `%g`) lose digits on main and on the tag today, filed as
  [#1762](https://github.com/InauguralSystems/EigenScript/issues/1762).
  Round 0 missed them; the critic found them. R1.7, N14's int half, fixes
  both writers by routing them through the one N6 number writer:
  `store_json_encode` (ext_store.c:184-202) writes an int as exact digits
  and a float as its shortest round-trip repr, replacing the int32 `%d` arm
  and `%.15g`; `db_build_query` (ext_db.c:57-58) binds the same text
  instead of `"%g"`. N13's refusal of a non-finite value stays inside the
  encoder (R2.3). If #1762 lands on main first (it does not depend on ints),
  R1.7 inherits the fix and only adds the int arm. Its MAP entries are the
  row `N14.store-exact-digits` and the gate `gate.N14.db-param-exact`.

**The `q7` column** (design round 3) names the Q7 class of each continuous
parameter a builtin converts: an ordered subset of `geometry`, `bounded`,
`magnitude`, or `-`. The inventory refuses any other token, and checks the
column against the note both ways: a row's note says "continuous" exactly
when its `q7` column is not `-`.

**Counts.** See the `## Builtins` header in the generated
[phase2-inventory.txt](phase2-inventory.txt) for the numeric builtin total,
class totals, historical LOSS names and total, and Q7 totals.
`tools/phase2_inventory.py --check` checks that file against the source and
the table below; this prose does not duplicate its figures.

The decided Q1 moved count, byte-value, handle, flag and selector rows
from other to int-requiring; `ppu_render_frame` is an int-requiring row;
design round 3
moved `buf_from_pcm16le` from float-producing to int-requiring (its inputs are
byte values, #1758 comment 6174964306) and corrected `gather` (its indices
truncate today). The historical LOSS families are:
- arithmetic: `abs`, `add`, `subtract`, `multiply`, `negative`, `sum`,
  `num_copy`;
- min/max and rounding: `min`, `max`, `floor`, `ceil`, `round`;
- bitwise: `sign_extend`, `hex`;
- clock, RNG and seeds: `monotonic_ns`, `random_int`, `seed_random`,
  `task_sched_seed`;
- shared counters and HTTP header decoding: `shared_incr`, `http_post` (R1.6b-D3);
- integer scanners: `scan_ints`, `scan_int_tokens`;
- ordering: `sort`, `sort_by`;
- store keys: `store_get`, `store_delete`, `store_update`, plus
  `store_query` and `db_query_value`, which decode integer text with
  `strtod`;
- writers that drop digits today (#1762): `store_put` (and `store_update`)
  through `%.15g`, `db_execute` and `db_query_json` (and `db_query_value`)
  through `%g`;
- JSON and parsing: `json_decode`, `json_path`, `num`, `json_encode`,
  `json_build`.

Probes on the main binary (0.46.0, built 2026-10-13; not the tag) show the
current state behind several rows:
- `str of 3.0` prints `3`.
- `json_encode of [3.0, 0.1]` gives `[3,0.1]`.
- `9007199254740993 == 9007199254740992` is `true`: the lexer rounds.
- `store_get of [s, "c", 1.9]` finds record `"1"` (a silent truncating key).
- `store_get of [s, "c", 4294967297]` returns `null`, because the `(int)`
  cast is out of range (a pre-existing defect, filed as
  [#1760](https://github.com/InauguralSystems/EigenScript/issues/1760); R1.6's
  `eigs_int_arg` for the key closes it if it is still open then).

<!-- builtin-table:begin -->
| builtin | class | loss | q7 | note |
|---|---|---|---|---|
| `abs` | int-preserving | LOSS | - | Lua math.abs (integer/float); abs of INT64_MIN raises (N4b) |
| `acos` | float-producing | - | - | Lua math.acos |
| `add` | int-preserving | LOSS | - | scalar arm mirrors `+` (overflow raises, (A)); buffer arms stay float |
| `append` | other | - | - | appends any value; VAL_NUM appears only as a diagnostic default |
| `asin` | float-producing | - | - | Lua math.asin |
| `assert` | other | - | - | message via value_to_string (N6) |
| `atan` | float-producing | - | - | Lua math.atan |
| `atan2` | float-producing | - | - | Lua math.atan(y, x) |
| `audio_capture_open` | int-requiring | - | - | freq (samples per second): N5, then the C int range; channels: N5, then the domain 1..255 (Q1; R1.6e-D1), checked before SDL/device/tape operations; returns an int device id |
| `audio_envelope` | float-producing | - | magnitude | float samples; the attack and release times are continuous durations: a sample count the C int cannot hold raises (Q7 magnitude) |
| `audio_gain` | float-producing | - | - | float samples |
| `audio_mix` | float-producing | - | - | float samples |
| `audio_music_play` | int-requiring | - | - | loop count: N5, then the C int range (Q1) |
| `audio_music_volume` | other | - | bounded | the volume is a continuous gain: clamped to SDL_mixer's 0..128, then rounded (Q7 bounded) |
| `audio_noise` | float-producing | - | magnitude | float samples; the duration is continuous: a sample count the C int cannot hold raises (Q7 magnitude) |
| `audio_open` | int-requiring | - | - | freq (samples per second): N5, then the C int range; channels: N5, then the domain 1..255 (Q1; R1.6e-D1), checked before SDL/device/tape operations; returns an int device id |
| `audio_pause` | int-requiring | - | - | the pause flag is discrete: N5 (Q1; today `(int)0.5` silently un-pauses) |
| `audio_play` | other | - | bounded | the samples are continuous: clamped to [-1, 1], then rounded to int16 (Q7 bounded; today they truncate); returns a channel number |
| `audio_play_loop` | int-requiring | - | bounded | loop count: N5, then the C int range (Q1); the samples are continuous: clamped and rounded to int16 (Q7 bounded); returns a channel |
| `audio_queue_size` | int-preserving | - | - | byte count (computed in a double, below 2^53) |
| `audio_saw` | float-producing | - | magnitude | float samples; the duration is continuous: a sample count the C int cannot hold raises (Q7 magnitude) |
| `audio_sine` | float-producing | - | magnitude | float samples; the duration is continuous: a sample count the C int cannot hold raises (Q7 magnitude) |
| `audio_square` | float-producing | - | magnitude | float samples; the duration is continuous: a sample count the C int cannot hold raises (Q7 magnitude) |
| `audio_stop` | int-requiring | - | - | channel number |
| `audio_stream_open` | int-requiring | - | - | freq (samples per second): N5, then the C int range; channels: N5, then the domain 1..255 (Q1; R1.6e-D1), checked before SDL/device/tape operations; returns an int device id |
| `audio_stream_push` | other | - | bounded | the samples are continuous: clamped to [-1, 1], then rounded to int16 (Q7 bounded) |
| `audio_stream_queued` | int-preserving | - | - | sample count |
| `audio_sweep` | float-producing | - | magnitude | float samples; frequencies and amplitude stay floats; the duration is continuous: a sample count the C int cannot hold raises (Q7 magnitude); the wave selector is integer-valued: N5 (Q1) |
| `audio_volume` | int-requiring | - | bounded | channel index: N5 (Q1); the volume is a continuous gain: clamped to the mixer's range (Q7 bounded) |
| `to_int` | int-requiring | - | - | #2484: exact N5 conversion of a number to int64 |
| `popcount` | int-requiring | - | - | #2734: count set bits in an exact 64-bit two's-complement word |
| `ctz` | int-requiring | - | - | #2734: count trailing zeros (64 for zero) in an exact 64-bit two's-complement word |
| `clz` | int-requiring | - | - | #2734: count leading zeros (64 for zero) in an exact 64-bit two's-complement word |
| `bit_and` | int-requiring | - | - | Lua `&` (§3.4.2): exact int64 operands, exact int64-pattern result (N8, R1.5) |
| `bit_not` | int-requiring | - | - | Lua unary `~` |
| `bit_or` | int-requiring | - | - | Lua `\|` |
| `bit_shl` | int-requiring | - | - | Lua `<<` (R1.5): count >=64 or <=-64 gives 0; a negative count shifts logically right |
| `bit_shr` | int-requiring | - | - | Lua `>>` (N8, R1.5) is logical; count >=64 or <=-64 gives 0; a negative count shifts left |
| `bit_xor` | int-requiring | - | - | Lua binary `~` |
| `buf_copy` | int-requiring | - | - | offsets and counts |
| `buf_deinterleave` | int-requiring | - | - | channel count and index |
| `buf_dot` | float-producing | - | - | buffer dot product |
| `buf_fill` | float-producing | - | - | fills float storage; offsets by N5 |
| `buf_from_list` | float-producing | - | - | buffer storage is float: an int element converts (Q2) |
| `buf_from_pcm16le` | int-requiring | - | - | its input elements are byte values: each is read through the Q1 byte reader (N5, then 0..255), so a byte of 300 or 1.5 raises `value` (#1758 comment 6174964306; today 300 and 1.5 decode silently); the decoded samples are floats |
| `buf_get` | int-requiring | - | - | index; returns the float element |
| `buf_len` | int-preserving | - | - | element count |
| `buf_mix` | float-producing | - | - | float storage |
| `buf_peak` | float-producing | - | - | float max abs |
| `buf_resample_linear` | float-producing | - | - | float storage |
| `buf_scale_range` | float-producing | - | - | float storage |
| `buf_set` | int-requiring | - | - | index; the value converts to float storage (Q2) |
| `buf_to_pcm16le` | other | - | bounded | the samples are continuous: clamped to [-1, 1] and rounded (Q7 bounded, today's behaviour); the result is byte values |
| `buffer` | int-requiring | - | - | size or [rows, cols] |
| `ceil` | int-preserving | LOSS | - | Lua math.ceil: an int when the result fits int64, else a float |
| `channel` | int-preserving | - | - | handle dict with int id/gen fields |
| `channel_closed` | int-requiring | - | - | channel handle ids |
| `char_at` | int-requiring | - | - | string position (Lua string.sub) |
| `chr` | int-requiring | - | - | byte 1..255, already exactness-checked (Lua string.char) |
| `clock_unix` | float-producing | - | - | fractional seconds |
| `close_channel` | int-requiring | - | - | channel handle ids |
| `copy_into` | int-requiring | - | - | offset; values convert to float storage |
| `cos` | float-producing | - | - | Lua math.cos |
| `db_execute` | other | LOSS | - | binds every numeric parameter with `%g`, 6 significant digits (ext_db.c:57-58, #1762). R1.7: the N6/N14 writer |
| `db_query_json` | other | LOSS | - | binds parameters with `%g` (#1762); encodes rows (N14) |
| `db_query_value` | other | LOSS | - | binds parameters with `%g` (#1762); decodes a numeric column with strtod, so integer text beyond 2^53 rounds |
| `dispatch` | int-requiring | - | - | integer table key, already exactness-checked |
| `divide` | float-producing | - | - | mirrors `/` (Lua §3.4.1: always float) |
| `dot` | float-producing | - | - | buffer dot product |
| `eprint` | other | - | - | N6 printing via value_to_string, to stderr (#1636) |
| `exec_capture` | other | - | magnitude | the timeout is a continuous duration in seconds: a poll interval the C int cannot hold raises (Q7 magnitude); returns exit status ints |
| `exit` | int-requiring | - | - | exit code: N5, then the C int range (Q1) |
| `exp` | float-producing | - | - | Lua math.exp |
| `expm1` | float-producing | - | - | C libm expm1; accurate near zero (#2652) |
| `f64_from_bytes` | int-requiring | - | - | 8 byte values: N5, then 0..255 (Q1; the modulo-256 wrap is gone); the float result's NaN is canonical (N12) |
| `f64_to_bytes` | other | - | - | float to 8 byte ints; f64_bits (N12) is the int-valued sibling |
| `fill` | int-requiring | - | - | count |
| `floor` | int-preserving | LOSS | - | Lua math.floor: an int when the result fits int64, else a float |
| `gather` | int-requiring | - | - | each index, from a list or an index buffer, is integer-valued: N5 raises on 1.5 (today `flat_index_at` truncates: `gather of [t, ib]` with `ib[0]` = 1.5 returns `[11, 22]`, probed); returns elements unchanged |
| `get_at` | int-requiring | - | - | index, row and col; returns the element |
| `get_observer_thresholds` | float-producing | - | - | observer thresholds (O3 drops h_low from the tape only) |
| `gfx_circle` | other | - | geometry,bounded | centre and radius are continuous geometry: the circle is clipped in float space against the drawable area, then rounded; the colour channels are continuous and bounded: clamped to 0..255, then rounded (Q7) |
| `gfx_clear` | other | - | bounded | the colour channels are continuous and bounded: clamped to 0..255, then rounded (Q7) |
| `gfx_clip` | other | - | geometry | the clip rect is continuous geometry: intersected with the drawable area in float space, then rounded (Q7) |
| `gfx_delay` | other | - | magnitude | the milliseconds are a continuous duration: rounded; a delay Uint32 cannot hold raises (Q7 magnitude) |
| `gfx_fb` | int-requiring | - | geometry | w and h lay out the pixel buffer (integer-valued: N5, Q1); its elements are palette bytes read through the Q1 byte reader; dx, dy and scale are continuous geometry: the destination rect is clipped in float space, then rounded (Q7) |
| `gfx_font_open` | int-requiring | - | - | point size in pixels, an exact integer in 1..65535 (N5) |
| `gfx_line` | other | - | geometry,bounded | the endpoints are continuous geometry: the segment is clipped in float space against the drawable area, then rounded; the colour is bounded (Q7) |
| `gfx_open` | other | - | magnitude | window width and height are continuous sizes with no drawable area yet to clip against: rounded, and a size the C int cannot hold raises (Q7 magnitude) |
| `gfx_point` | other | - | geometry,bounded | the position is continuous geometry: a point outside the drawable area draws nothing; the colour is bounded (Q7) |
| `gfx_poll` | int-preserving | - | - | event fields x, y, scancode, button are ints |
| `gfx_polygon` | other | - | geometry,bounded | continuous vertices determine even-odd scanline spans clipped to the drawable area. Colour channels and alpha use bounded rounding (Q7) |
| `gfx_read` | other | - | geometry | the origin is continuous geometry: rounded, and a point outside the drawable area reads nothing (Q7); returns the channel values as ints |
| `gfx_rect` | other | - | geometry,bounded | the rect is continuous geometry: intersected with the drawable area in float space, then rounded; the colour is bounded (Q7) |
| `gfx_rrect` | other | - | geometry,bounded | the rect and radius are continuous geometry: clipped in float space, then rounded; the colour is bounded (Q7) |
| `gfx_text` | other | - | geometry,bounded | the position and scale are continuous geometry: each glyph cell is clipped in float space, then rounded; the colour is bounded (Q7) |
| `gfx_text_height` | int-preserving | - | magnitude | pixel height, an int; the scale is continuous, and a measurement has no drawable area to clip against: rounded, and a scale the C int cannot hold raises (Q7 magnitude) |
| `gfx_text_ink` | other | - | magnitude | four integer pixel edges; the continuous scale and optional draw origin determine the bitmap cell boundaries before rounding, and an extent outside int64 raises |
| `gfx_text_width` | int-preserving | - | magnitude | pixel width, an int; the scale is continuous, and a measurement has no drawable area to clip against: rounded, and a scale the C int cannot hold raises (Q7 magnitude) |
| `gfx_ticks` | int-preserving | - | - | SDL ticks (Uint32 ms) |
| `hex` | int-requiring | LOSS | - | refuses above 2^53 by a double compare, so int 2^53+1 reads as 2^53 and passes silently |
| `http_early_bind` | int-requiring | - | - | port |
| `http_fetch` | other | - | magnitude | continuous timeout seconds: finite 0.001..300, rounded up to milliseconds; final status is an int (#2375) |
| `http_post` | other | LOSS | - | header JSON ints decode exactly (N14, B6); lossy before R1.6 |
| `http_respond` | int-requiring | - | - | optional status: N5, then 200..599; request-only (#2351), null return |
| `http_route` | other | - | - | formats via value_to_string |
| `http_route_authed` | other | - | - | formats via value_to_string |
| `http_serve` | int-requiring | - | - | port |
| `http_static` | other | - | - | formats via value_to_string |
| `index_of` | int-preserving | - | - | byte index or -1 |
| `inflate` | int-requiring | - | - | byte values: N5, then 0..255 (Q1; the modulo-256 wrap is gone) |
| `join` | other | - | - | elements via value_to_string (N6) |
| `json_build` | other | LOSS | - | N14 encoder; exact int text arm written in R1.2, live from R1.3; float text stays on the bridge until R1.7 |
| `json_decode` | other | LOSS | - | N14 decoder; integer text decodes through strtod (a double) |
| `json_encode` | other | LOSS | - | N13/N14 encoder; reads values through eigs_num_arg; its `default:` writes null (builtins.c:998) |
| `json_path` | other | LOSS | - | exact int text reader written in R1.2; decoder int production remains R1.6, float text R1.7 (N14, N6) |
| `leaky_relu` | float-producing | - | - | ML activation (float tensors; no Lua counterpart) |
| `len` | int-preserving | - | - | count (Lua `#` is an integer) |
| `list_contains` | other | - | - | equality via values_equal (N2) |
| `list_index_of` | int-preserving | - | - | returns an index; equality via values_equal (N2) |
| `list_insert_at` | int-requiring | - | - | position (Lua table.insert) |
| `list_remove_at` | int-requiring | - | - | position (Lua table.remove) |
| `list_slice` | int-requiring | - | - | start and end indices |
| `list_truncate` | int-requiring | - | - | new length |
| `log` | float-producing | - | - | Lua math.log; log of 0 is -inf (N11) |
| `log10` | float-producing | - | - | C libm base-10 logarithm (#2624) |
| `log1p` | float-producing | - | - | C libm log1p; accurate near zero (#2652) |
| `log2` | float-producing | - | - | C libm base-2 logarithm (#2624) |
| `log_softmax` | float-producing | - | - | ML (float) |
| `matmul` | float-producing | - | - | float tensors |
| `matmul_at` | float-producing | - | - | float tensors |
| `matmul_bt` | float-producing | - | - | float tensors |
| `max` | int-preserving | LOSS | - | Lua math.max returns the winning argument with its own subtype; empty input raises `value` in both call forms and strict modes (R1.6b-D2, #1895); a NaN argument makes the result NaN (Q8: IEEE 754-2019 maximum) |
| `mean` | float-producing | - | - | arithmetic mean |
| `min` | int-preserving | LOSS | - | Lua math.min; empty input raises `value` in both call forms and strict modes (R1.6b-D2, #1895); a NaN argument makes the result NaN (Q8: IEEE 754-2019 minimum) |
| `monotonic_ms` | float-producing | - | - | fractional milliseconds |
| `monotonic_ns` | int-preserving | LOSS | - | exact below 2^53 ns (104 days of uptime), a rounded double after; an exact int under N1 |
| `multiply` | int-preserving | LOSS | - | scalar arm mirrors `*` (overflow raises, (A)); buffer arms float |
| `nearest_in_range` | float-producing | - | - | geometry floats; the `index` field is an int |
| `nearest_in_range_all` | float-producing | - | - | geometry floats; the `index` field is an int |
| `negative` | int-preserving | LOSS | - | mirrors unary `-`; negating INT64_MIN raises (N4b) |
| `net_accept` | int-requiring | - | - | socket handle |
| `net_close` | int-requiring | - | - | socket handle |
| `net_dial` | int-requiring | - | - | port; returns a handle |
| `net_listen` | int-requiring | - | - | port; returns a handle |
| `net_port` | int-requiring | - | - | socket handle; returns a port |
| `net_recv` | int-requiring | - | - | handle and max bytes |
| `net_send` | int-requiring | - | - | the handle and the byte values: N5, bytes then 0..255 (Q1; the modulo-256 wrap is gone) |
| `norm` | float-producing | - | - | L2 norm |
| `num` | other | LOSS | - | N10 parser: integer text decodes through strtod today (a double) |
| `num_copy` | int-preserving | LOSS | - | copies a number and must keep its subtype; today re-boxes through a double |
| `numerical_grad` | float-producing | - | - | finite differences |
| `numerical_grad_cols` | float-producing | - | - | finite differences; column indices int |
| `numerical_grad_rows` | float-producing | - | - | finite differences; row indices int |
| `observe` | other | - | - | observer readouts (O4) |
| `ord` | int-preserving | - | - | byte code (Lua string.byte) |
| `pi` | float-producing | - | - | Lua math.pi |
| `pow` | float-producing | - | - | mirrors `^` (Lua §3.4.1: exponentiation is always float) |
| `ppu_render_frame` | int-requiring | - | - | reads the emulated memory buffer through `buffer_read_byte`: byte values by N5, then 0..255 (Q1; the modulo-256 wrap is gone) |
| `print` | other | - | - | N6 printing via value_to_string |
| `random` | float-producing | - | - | Lua math.random() in [0,1) |
| `random_hex` | int-requiring | - | - | digit count |
| `random_int` | int-requiring | LOSS | - | Lua math.random(m, n) is an integer; bounds read as doubles today |
| `random_normal` | float-producing | - | - | dims int; samples float |
| `range` | int-preserving | - | - | bounds by N5; the elements are ints (floats today, inside int range) |
| `read_bytes` | int-preserving | - | - | byte values 0..255 |
| `read_bytes_buf` | int-requiring | - | - | cap and length; bytes stored as floats |
| `read_text` | other | - | - | string result; numeric over-cap size is internal tape metadata (#1668), with no numeric argument or successful numeric result |
| `record_history` | other | - | - | truthiness flag in; previous flag out |
| `recv` | int-requiring | - | - | channel handle ids |
| `recv_timeout` | int-requiring | - | magnitude | the channel handle: N5 (Q1); the milliseconds are a continuous duration: a timeout the C long cannot hold raises (Q7 magnitude) |
| `relu` | float-producing | - | - | ML activation (float tensors; no Lua counterpart) |
| `reshape` | int-requiring | - | - | rows and cols |
| `round` | int-preserving | LOSS | - | no Lua counterpart; follows floor and ceil (Q4) |
| `sandbox_run` | int-requiring | - | - | iteration, byte and work limits; returns line ints |
| `scan_int_tokens` | int-preserving | LOSS | - | integers accumulate in a double |
| `scan_ints` | int-preserving | LOSS | - | integers accumulate in a double |
| `scatter_add` | float-producing | - | - | indices are exactness-checked today, but raise an index error for 1.5; R1.6 reads them through the N5 index reader (`value`); float accumulation |
| `seed_random` | int-requiring | LOSS | - | `(long)` of a double; Lua randomseed takes integers |
| `send` | int-requiring | - | - | channel handle ids |
| `set_at` | int-requiring | - | - | index, row and col; a buffer value converts to float |
| `set_exit_code` | int-requiring | - | - | graceful exit code: N5, then 0..255 (Q1); main #1909 already checks fractions and range; R1.6-S2 stages the bridge migration with exit in round c |
| `sgd_update` | float-producing | - | - | float update |
| `sgd_update_cols` | float-producing | - | - | column indices int |
| `sgd_update_rows` | float-producing | - | - | row indices int |
| `shape` | int-preserving | - | - | dimension counts |
| `shared_delete` | int-preserving | - | - | removed count |
| `shared_incr` | int-preserving | LOSS | - | shared counter: delta and stored value in doubles |
| `shared_size` | int-preserving | - | - | entry count |
| `sign_extend` | int-requiring | LOSS | - | N5 exact int64 arguments and result; the #1896 contract masks to the low 1..64 bits before sign-extension; widths outside that range pass through |
| `sin` | float-producing | - | - | Lua math.sin |
| `softmax` | float-producing | - | - | ML (float) |
| `sort` | other | LOSS | - | exact int comparator written in R1.2, live from R1.3 (N2.sort-exact); from R2.2 floats sort by IEEE totalOrder, NaN after +inf (Q8) |
| `sort_by` | other | LOSS | - | numeric key kind retained for exact comparison in R1.2, live from R1.3; from R2.2 by IEEE totalOrder, NaN after +inf (Q8) |
| `spawn` | int-preserving | - | - | handle dict with int id/gen fields |
| `sqrt` | float-producing | - | - | Lua math.sqrt; sqrt of -1 is NaN (N11) |
| `state_at` | int-requiring | - | - | step index |
| `store_close` | int-requiring | - | - | handle id/gen |
| `store_collections` | int-requiring | - | - | handle id |
| `store_count` | int-requiring | - | - | handle and page ids; returns a count |
| `store_delete` | int-requiring | LOSS | - | key formatted `%d` of an `(int)` cast: 1.9 finds "1"; keys above INT_MAX are UB (probed) |
| `store_drop` | int-requiring | - | - | handle and page ids |
| `store_get` | int-requiring | LOSS | - | same key cast as store_delete; decodes records (N14) |
| `store_open` | int-preserving | - | - | handle dict with int id/gen fields |
| `store_put` | other | LOSS | - | the record encoder writes a non-int32 number with `%.15g`: 1234567890123456 is stored as 1234567890123460 and 0.1 + 0.2 as 0.3, on main and the tag (#1762). R1.7: the N6/N14 writer; R2.3: refusal inside the encoder |
| `store_query` | other | LOSS | - | decodes records; integer text through strtod (N14) |
| `store_update` | other | LOSS | - | same key cast as store_delete; re-puts through the `%.15g` encoder (#1762); N13/N14 |
| `str` | other | - | - | N6 printing via value_to_string |
| `str_from_bytes` | int-requiring | - | - | byte values: N5, then 0..255 (Q1; Lua string.char raises on 65.5 and on 256) |
| `stream_open` | int-requiring | - | - | element count, already floor-checked |
| `stream_write` | float-producing | - | - | writes a raw f64 |
| `substr` | int-requiring | - | - | start and length (Lua string.sub) |
| `subtract` | int-preserving | LOSS | - | scalar arm mirrors `-` (overflow raises, (A)) |
| `sum` | int-preserving | LOSS | - | an all-int input sums exactly, and overflow raises (A); today a guarded double sum |
| `tan` | float-producing | - | - | Lua math.tan |
| `task_alive` | int-requiring | - | - | task handle (packed below 2^53, exactness-checked) |
| `task_detach` | int-requiring | - | - | task handle |
| `task_join` | int-requiring | - | - | task handle |
| `task_kill` | int-requiring | - | - | task handle |
| `task_sched_seed` | int-requiring | LOSS | - | `(int64_t)` of a double |
| `task_self` | int-preserving | - | - | task handle |
| `task_send` | int-requiring | - | - | task handle |
| `task_sleep` | other | - | - | milliseconds of virtual time, kept as a float: no C integer conversion, so Q7 does not apply |
| `task_spawn` | int-preserving | - | - | returns a task handle |
| `tensor_load` | float-producing | - | - | float tensor; shape ints |
| `tensor_save` | float-producing | - | - | writes float cells |
| `text_builder_append` | other | - | - | formats via value_to_string (N6) |
| `text_builder_append_line` | other | - | - | formats via value_to_string (N6) |
| `thread_join` | int-requiring | - | - | thread handle id/gen |
| `throw` | other | - | - | message via value_to_string |
| `token_name` | int-requiring | - | - | token id |
| `try_recv` | int-requiring | - | - | channel handle ids |
| `num_type` | other | - | - | N7: int/float kind, null for a non-number |
| `type` | other | - | - | `type of` an int or a float is "num" ((B)) |
| `usleep` | other | - | magnitude | the microseconds are a continuous duration: rounded; a sleep the C int cannot hold raises (Q7 magnitude) |
| `vm_run_bytecode` | int-requiring | - | - | opcode bytes and ABI numbers |
| `write` | other | - | - | N6 printing |
| `write_bytes` | int-requiring | - | - | byte values: N5, then 0..255 (Q1; the modulo-256 wrap is gone); returns bytes written |
| `zeros` | int-requiring | - | - | size or [rows, cols]; elements are float 0.0 |
| `zeros_like` | float-producing | - | - | float zeros |
| `i8_wrapping_add` | int-requiring | - | - | N9: i8 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `i8_wrapping_sub` | int-requiring | - | - | N9: i8 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `i8_wrapping_mul` | int-requiring | - | - | N9: i8 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `i8_checked_add` | int-requiring | - | - | N9: i8 checked add; N5 then type range without masking; exact int result (Rust std) |
| `i8_checked_sub` | int-requiring | - | - | N9: i8 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `i8_checked_mul` | int-requiring | - | - | N9: i8 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `i8_saturating_add` | int-requiring | - | - | N9: i8 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `i8_saturating_sub` | int-requiring | - | - | N9: i8 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `i8_saturating_mul` | int-requiring | - | - | N9: i8 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `i16_wrapping_add` | int-requiring | - | - | N9: i16 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `i16_wrapping_sub` | int-requiring | - | - | N9: i16 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `i16_wrapping_mul` | int-requiring | - | - | N9: i16 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `i16_checked_add` | int-requiring | - | - | N9: i16 checked add; N5 then type range without masking; exact int result (Rust std) |
| `i16_checked_sub` | int-requiring | - | - | N9: i16 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `i16_checked_mul` | int-requiring | - | - | N9: i16 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `i16_saturating_add` | int-requiring | - | - | N9: i16 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `i16_saturating_sub` | int-requiring | - | - | N9: i16 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `i16_saturating_mul` | int-requiring | - | - | N9: i16 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `i32_wrapping_add` | int-requiring | - | - | N9: i32 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `i32_wrapping_sub` | int-requiring | - | - | N9: i32 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `i32_wrapping_mul` | int-requiring | - | - | N9: i32 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `i32_checked_add` | int-requiring | - | - | N9: i32 checked add; N5 then type range without masking; exact int result (Rust std) |
| `i32_checked_sub` | int-requiring | - | - | N9: i32 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `i32_checked_mul` | int-requiring | - | - | N9: i32 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `i32_saturating_add` | int-requiring | - | - | N9: i32 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `i32_saturating_sub` | int-requiring | - | - | N9: i32 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `i32_saturating_mul` | int-requiring | - | - | N9: i32 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `i64_wrapping_add` | int-requiring | - | - | N9: i64 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `i64_wrapping_sub` | int-requiring | - | - | N9: i64 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `i64_wrapping_mul` | int-requiring | - | - | N9: i64 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `i64_checked_add` | int-requiring | - | - | N9: i64 checked add; N5 then type range without masking; exact int result (Rust std) |
| `i64_checked_sub` | int-requiring | - | - | N9: i64 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `i64_checked_mul` | int-requiring | - | - | N9: i64 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `i64_saturating_add` | int-requiring | - | - | N9: i64 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `i64_saturating_sub` | int-requiring | - | - | N9: i64 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `i64_saturating_mul` | int-requiring | - | - | N9: i64 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `u8_wrapping_add` | int-requiring | - | - | N9: u8 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `u8_wrapping_sub` | int-requiring | - | - | N9: u8 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `u8_wrapping_mul` | int-requiring | - | - | N9: u8 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `u8_checked_add` | int-requiring | - | - | N9: u8 checked add; N5 then type range without masking; exact int result (Rust std) |
| `u8_checked_sub` | int-requiring | - | - | N9: u8 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `u8_checked_mul` | int-requiring | - | - | N9: u8 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `u8_saturating_add` | int-requiring | - | - | N9: u8 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `u8_saturating_sub` | int-requiring | - | - | N9: u8 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `u8_saturating_mul` | int-requiring | - | - | N9: u8 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `u16_wrapping_add` | int-requiring | - | - | N9: u16 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `u16_wrapping_sub` | int-requiring | - | - | N9: u16 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `u16_wrapping_mul` | int-requiring | - | - | N9: u16 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `u16_checked_add` | int-requiring | - | - | N9: u16 checked add; N5 then type range without masking; exact int result (Rust std) |
| `u16_checked_sub` | int-requiring | - | - | N9: u16 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `u16_checked_mul` | int-requiring | - | - | N9: u16 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `u16_saturating_add` | int-requiring | - | - | N9: u16 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `u16_saturating_sub` | int-requiring | - | - | N9: u16 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `u16_saturating_mul` | int-requiring | - | - | N9: u16 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `u32_wrapping_add` | int-requiring | - | - | N9: u32 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `u32_wrapping_sub` | int-requiring | - | - | N9: u32 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `u32_wrapping_mul` | int-requiring | - | - | N9: u32 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `u32_checked_add` | int-requiring | - | - | N9: u32 checked add; N5 then type range without masking; exact int result (Rust std) |
| `u32_checked_sub` | int-requiring | - | - | N9: u32 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `u32_checked_mul` | int-requiring | - | - | N9: u32 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `u32_saturating_add` | int-requiring | - | - | N9: u32 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `u32_saturating_sub` | int-requiring | - | - | N9: u32 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `u32_saturating_mul` | int-requiring | - | - | N9: u32 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `u64_wrapping_add` | int-requiring | - | - | N9: u64 wrapping add; N5 then type range without masking; exact int result (Rust std) |
| `u64_wrapping_sub` | int-requiring | - | - | N9: u64 wrapping sub; N5 then type range without masking; exact int result (Rust std) |
| `u64_wrapping_mul` | int-requiring | - | - | N9: u64 wrapping mul; N5 then type range without masking; exact int result (Rust std) |
| `u64_checked_add` | int-requiring | - | - | N9: u64 checked add; N5 then type range without masking; exact int result (Rust std) |
| `u64_checked_sub` | int-requiring | - | - | N9: u64 checked sub; N5 then type range without masking; exact int result (Rust std) |
| `u64_checked_mul` | int-requiring | - | - | N9: u64 checked mul; N5 then type range without masking; exact int result (Rust std) |
| `u64_saturating_add` | int-requiring | - | - | N9: u64 saturating add; N5 then type range without masking; exact int result (Rust std) |
| `u64_saturating_sub` | int-requiring | - | - | N9: u64 saturating sub; N5 then type range without masking; exact int result (Rust std) |
| `u64_saturating_mul` | int-requiring | - | - | N9: u64 saturating mul; N5 then type range without masking; exact int result (Rust std) |
| `u64_compare` | int-requiring | - | - | N9: N5 int64 bit patterns; unsigned order gives int -1, 0 or 1 (Rust std) |
| `u64_div` | int-requiring | - | - | N9: N5 int64 bit patterns; unsigned quotient as int64 bits; zero raises value (Rust std) |
| `u64_rem` | int-requiring | - | - | N9: N5 int64 bit patterns; unsigned remainder as int64 bits; zero raises value (Rust std) |
| `u64_to_string` | int-requiring | - | - | N9: N5 int64 bit pattern to unsigned decimal string (Rust std) |
| `fround` | float-producing | - | - | N9: int converts to f64 first; f64 to f32 to f64, float result; R2.2 retires the prior result guard, so float32 overflow gives ±inf (strict opt-in traps) |
| `f64_bits` | int-preserving | - | - | N12: exact signed int64 representation; int input first converts to f64 like f64_to_bytes (Q2); non-number raises |
| `f64_from_bits` | int-requiring | - | - | N12: N5 exact int64 bit pattern; float result passes through the canonical NaN writer |
| `buf_get_bits` | int-requiring | - | - | N12 / R24-1: index mirrors buf_get; raw stored bits return as an exact signed int64, preserving NaN payloads |
| `buf_set_bits` | int-requiring | - | - | N12 / R24-1: index mirrors buf_set; N5 exact int64 bit pattern stores verbatim, returning null |
<!-- builtin-table:end -->

**Builtins to add**, outside the checked table until they exist:
- `num_type` (N7);

R2.4 adds the N12 representation family above: `f64_bits`, `f64_from_bits`,
`buf_get_bits` and `buf_set_bits` (the buffer pair is named by R24-1).

**N9 width family (R1.6g, in the checked table above):**

The decided width family ([#1758 comment 6304880619](https://github.com/InauguralSystems/EigenScript/issues/1758#issuecomment-6304880619)):
  `<type>_<mode>_<op>`, with types `i8 i16 i32 i64 u8 u16 u32 u64`, modes
  `wrapping checked saturating`, and ops `add sub mul` (72 builtins, one
  table-driven implementation in `builtins_int.c`). Examples:
  `i64_wrapping_add`, `u8_checked_add`, `i8_saturating_sub`.
  N5 accepts integral floats and refuses fractions; operands must then fit
  the named type's range, without masking. `i64` and `u64` accept every
  int64; u64 uses its int64 bit pattern (`-1` is u64 max). Results are ints:
  wrapping reduces modulo the width, checked raises `value` naming the
  builtin on overflow, and saturating clamps to the type's range.
- `u64_compare` (returns -1, 0 or 1), `u64_div`, `u64_rem`, and unary
  `u64_to_string`; a zero divisor raises. Rust's std is the oracle, with
  `as u64` / `as i64` mapping the bit pattern. No width-family negation,
  shifts, division, remainder or power are added.
- `fround`: `(double)(float)x`, converting an int first and returning a
  float (JavaScript's `Math.fround`). Together these are the 77 builtins added by R1.6g.

---

## 7. Semantics-to-sites map

Each item lists the files and functions that implement it. The site lists
inside each function are in `docs/design/phase2-inventory.txt`. All line
numbers are at `0740af03`.

- **N1 (int literals, decimal outside int64 gives a float, hex must be below 2^64):**
  - #2692 amends N1. A hex literal of 2^64 or more is a parse error
    naming the literal. Lua 5.4 wraps such literals, losing the high
    digits. Leading zeros do not count. A value below 2^64 still gives
    the signed two's-complement int64 with those bits.
  - lexer.c:717-753 (number lexing, hex accumulated in a double at `0740af03`);
    the token's `num_val` (eigenscript.h:188);
  - parser.c:791 (`TOK_NUM` to `AST_NUM`, `data.num`);
  - compiler.c:2071-2077 (`AST_NUM` emission, reading the renamed payload):
    from R1.3 an int literal emits the new `OP_INT_ZERO`/`OP_INT_ONE`/
    `OP_INT_CONST`, and a float literal keeps `OP_NUM_ZERO`/`OP_NUM_ONE`/
    `OP_CONST` (§2.7); compiler.c:2929/2985/3030 (index fast paths read
    `data.num`);
  - vm.h `OpCode` (the three opcodes appended, each `/*obs:NONE*/`), and the
    exhaustive switches that must name them: `op_name` (chunk.c:337),
    `op_verify_operands` (chunk.c:466), `op_verify_stack_effect`
    (chunk.c:615), `op_stack_effect` (compiler.c:305); the interpreter's
    dispatch table (vm.c:3091) and three new CASEs; `tests/test_opcode_abi.c`;
  - chunk.c:193-260 (constant pool dedup: `const_hash_value`, `const_equal`,
    `chunk_add_constant_ex`, which must key on kind and bits);
  - vm.c:3238 `CASE(CONST)` and 3257 `CASE(NUM_ZERO)`/`NUM_ONE`: renamed,
    float meaning unchanged;
  - the JIT: the scanner refuses the new opcodes in round 1 (round 5 emits
    them); its `NUM_ZERO`/`NUM_ONE`/`CONST` emitters (jit.c:2797/2816) keep
    their float meaning (§4.2);
  - the leaf evaluator: its scanner refuses the new opcodes (chunk.c:1129,
    the `default:`); its `CONST`, `NUM_ZERO` and `NUM_ONE` arms
    (vm.c:1866-1877) keep their float meaning (§4.5);
  - lint.c, lint_host.c and eigenlsp.c (the `AST_NUM` type knowledge, 34
    sites);
  - `src/freestanding/mini_strtod.c`;
  - ouroboros `src/frontend.eigs` (the AOT's lexer).
- **N2 (subtype visible; exact comparison across kinds):**
  - vm.c:3579 `CASE(EQ)`, 3600 `CASE(NE)` and 3621 `NUM_CMP`;
  - eigenscript.c:2849 `values_equal_impl`;
  - builtins.c:5868 `sort_cmp_num`, and `sort_by`, `list_contains`,
    `list_index_of`;
  - JIT comparisons bail on SMI (§4.1).
  - The exact int/float compare:
    - if the float is NaN, the result is unordered (every comparison
      false except `!=`);
    - if `f >= 2^63`, the float is greater than every int; if `f < -2^63`,
      it is smaller;
    - otherwise compare `i` with `fl = (int64_t)floor(f)`: `i < fl` or
      `i > fl` decides, and when `i == fl` the float is greater exactly when
      `f != floor(f)`.
    - Lua's `LTintfloat`/`EQintfloat` (lvm.c) reach the same answers by
      converting whichever side converts exactly.
  - **Ordering exception, RULING R22-1 (2026-11-02, #1758):** `sort`,
    `sort_by` and `min`/`max` first use this exact numeric comparison, then
    order `-0.0` before the equivalent class `{int 0, +0.0}`. An integer
    has no signed zero (Julia's mixed-type `isless` precedent). Equivalent
    elements retain input order; `min`/`max` retain the first equivalent
    winner. Thus `[0.0, 0, -0.0]` sorts as `[-0.0, 0.0, 0]`. The R1.7
    stability contract now applies to ordering equivalence, which excludes
    the negative-zero pair. Numeric `==` still equates all three zeros.
- **N3 (`+ - *` on ints give an int; overflow raises):**
  - vm.c:3290 `ARITH_FAST`, 3324 `CASE(ADD)` and 3377 `NUM_BINOP`
    (SUB, MUL);
  - builtins_tensor.c `op_add`, `op_sub`, `op_mul` and
    `tensor_elementwise` (the scalar arms of `add`, `subtract`,
    `multiply`), plus `sum` and `shared_incr`;
  - JIT bails (§4.1);
  - the leaf's `ADD`/`SUB`/`MUL` arm (vm.c:1933-1956): bails unless both
    operands are floats in round 1, so int, mixed and overflowing operations
    take the generic path (§4.5).
- **N4 (`/` float; `//` new; `%` floor; division by zero):**
  - vm.c:3407 `CASE(DIV)` (int/int gives a float) and 3432 `CASE(MOD)`
    (fmod becomes floor-mod; int by zero raises);
  - **new `OP_IDIV`**, appended at the end of `OpCode` (vm.h). The
    extend-vm checklist applies: dispatch table, handler, `op_name`
    (chunk.c), `op_stack_effect` (compiler.c), an `/*obs:NONE*/` marker
    (`tools/obs_marker_check.sh`) and `tests/test_opcode_abi.c`. Appending
    needs no `EIGS_BYTECODE_ABI` bump.
  - Lexer: `//` lexes as two `TOK_SLASH` today, so a new `TOK_SLASH_SLASH`
    is appended to the token enum, the X2 table (lexer.c:241) and the token
    text (lexer.c:357). `//=` is appended too and uses the X3 table. Keep
    both text homes (`tok_base_string` and `tok_type_name`) in lockstep;
    `tok_base_string_id_count` follows the last appended token, since
    `TOK_EOF` keeps its existing ID. Append-only compound tokens also need
    the parser's compound predicate and conversion outside the old range.
  - parser.c (multiplicative level), fmt.c, lint, the LSP and ouroboros
    `frontend.eigs`;
  - JIT MOD (§4.2).
  - Float and mixed `//` follow CPython's `float_divmod` quotient correction
    (#1882): derive `(a - fmod(a,b)) / b`, subtract one for an opposite-sign
    nonzero remainder, then floor and snap upward when the fractional part
    exceeds 0.5; a zero quotient takes the sign of `a/b`. This gives
    `1.0 // 0.1 == 9.0` and `1e-300 // -1e300 == -1.0`, unlike `floor(a/b)`.
    The VM's `CASE(IDIV)` is the only evaluator; the JIT and leaf refuse it.
  - Float `x % 0` (NaN), `x / 0` (inf) and float/mixed `x // 0`
    (`floor(x/0)`, ±inf or NaN) wait for N11 in round 2. All raise today;
    the `//` rule is #1758 comment 6294926822.
- **N4b (INT64_MIN edges):**
  - vm.c:3522 `CASE(NEG)` (int arm raises on INT64_MIN);
  - builtins.c `builtin_abs` (2056);
  - the new `OP_IDIV` (`x // -1`);
  - `CASE(MOD)`: `INT64_MIN % -1` is 0, computed without `idiv`, which
    faults on x86.
- **N5 (float-to-int by the exact rule wherever an int is needed):**
  - eigenscript.h:1910 `num_to_i64_exact` (#1740);
  - every int-requiring row of §6, through `eigs_int_arg` (with
    `eigs_int_arg_range`, `eigs_byte_arg` for Q1's integer-valued
    parameters; the Q7 readers `eigs_geom_shape`, `eigs_bounded_arg` and
    `eigs_magnitude_arg` for its continuous ones);
  - vm.c index paths (`jit_helper_index_get`/`set`, `CASE(INDEX_*)`) and
    `range_bound` (builtins.c:3877);
  - the JIT `OP_INDEX_SET` integrality guard (jit.c:4100-4112) stays
    correct, because a non-exact index goes to the helper;
  - the leaf's `INDEX_GET` arm (vm.c:1907-1931): in round 1 it bails on an
    int index (the generic path applies N5), and a float index still goes
    through `vm_index_is_int`;
  - `buffer_read_byte` and `finite_num_to_byte` (Q1 byte values), deleted
    in R1.6 (§2.7), and the byte reads `buffer_read_num` performs today:
    `buf_from_pcm16le` (builtins_buf.c:754, :756; #1758 comment 6174964306),
    `str_from_bytes` (:240), `f64_from_bytes` (:284), the zlib input (:351),
    `write_bytes` (builtins_host.c:1548) and `net_send` (ext_net.c:361), each
    through `buffer_byte_at` after R1.6 renames `buffer_read_num`;
  - the index reads: `gather`'s `flat_index_at` (builtins_tensor.c:1428-1440,
    both its list path and its buffer path truncate today) and
    `scatter_add` (:1036, exactness-checked but raising an index error),
    each through `buffer_index_at` or `eigs_int_arg` (N5, `value`);
  - the Q7 readers (§2.6) for every continuous parameter the `q7` column
    names: the gfx shapes (ext_gfx.c), the audio samples, gains and
    durations, `usleep`, `gfx_delay`, `exec_capture`, `recv_timeout`.
- **N6 (printing):**
  - eigenscript.c:2938 `eigs_num_text` (today integral doubles below 2^53
    print without `.0`) and 2957 `value_to_string`;
  - the f-string conversion (`EIGS_FSTR_CONV_NAME`, builtins.c:6207);
  - vm.c `obs_dump_num` (106);
  - chunk.c `chunk_disassemble`;
  - the JSON encoders (h);
  - trace.c's `%.17g` writers (2817, 2836, 2950), whose tape text is §7 T1;
  - `src/freestanding/mini_fmt.c`.
  - Also chunk.c:196, the constant dedup folding `-0.0` into `+0.0`. Under
    N6, `-0.0` prints `-0.0`, so the dedup must compare bits.
- **N7 (B: `type of` is `"num"`; `num_type`):**
  - builtins.c:864 `builtin_type`, unchanged;
  - `val_type_name(VAL_INT)` returns `"num"`;
  - vm.c:5476 `who`, which answers "number";
  - new `num_type` (builtins.c, registration at 6184).
- **N8 (bitwise on ints, Lua shift rules):**
  - vm.c:3459 `INT_BINOP_R` (`& 63` becomes Lua's rule; `>>` becomes
    logical) and 3548 `CASE(BNOT)`;
  - builtins.c:349-414 `bit_*`;
  - JIT bitwise is refused (§4.2).
- **N9 (width builtins):** new `builtins_int.c`, with §6's decided names,
  operand rules and Rust std oracle; `fround` (`(double)(float)x`).
- **N10 (`num of`):** builtins.c:494 `builtin_num`; the decided grammar is
  exactly the lexer's numeric-literal grammar, plus surrounding ASCII
  whitespace and an optional leading sign (#1758 comment 6304880619).
  Decimal integer text is an int when it fits int64 and a float otherwise;
  a decimal point or exponent selects float. Hex `0x`/`0X` integer text
  follows N1. Check the magnitude against 2^64 before applying the sign.
  A magnitude of 2^64 or more raises `value` (#2692).
  Partial input (#1638), empty/blank text,
  underscore separators, `0b`, `0o`, hex floats, `inf` and `nan` raise
  `value`. `try_parse` stays the non-raising form. Lua 5.4.9's `tonumber`
  is the oracle, with its `nil` corresponding to a raise. The two declared
  differences are hex floats, which Lua accepts, and oversized hex
  integers, which Lua wraps.
  MAP `N10.radix` pins both hex spellings and the two refused prefixes.
- **N11 (IEEE doubles; strict becomes opt-in):**
  - eigenscript.h:1876 `num_guard`, `num_guard_named`, `EIGS_NUM_MAX` and
    `STRICT_DOMAIN`: the 74 clamp sites (`num_guard` 60, `num_guard_named`
    6, `EIGS_NUM_MAX` 8);
  - vm.c `CASE(DIV)`, `CASE(MOD)` and the float/mixed arm of `CASE(IDIV)`:
    all three zero-divisor checks raise through R1.4; N11 changes them together
    to IEEE division, floor division (`floor(x/0)`, ±inf or NaN) and modulo
    (NaN), per #1758 comment 6294926822. Int `// 0` and `% 0` still raise;
  - builtins_tensor.c `op_sqrt` (711) and `op_log_safe` (729);
  - builtins.c `asin`/`acos` domain;
  - state.c:62 `st->strict` defaults to 1 and must become opt-in;
  - jit.c:2634 `max_normal_bits`;
  - the leaf's `num_guard(r)` (vm.c:1954), deleted with the others;
  - the consumers no token marks (§2.7): `values_equal_impl`'s identity
    shortcut (eigenscript.c, first line of the function) must not call a
    NaN box equal to itself; the sort comparators (`sort_cmp_num`,
    builtins.c:5868, and `sort_by`'s key comparison, 5815) order floats by
    IEEE `totalOrder`, NaN after +inf; `minmax_reduce` (builtins.c:2086-2088,
    `min`/`max`) propagates NaN (Q8, decided).
- **N12 (canonical NaN; payload fidelity through ints):**
  - value_slot.h:73 `slot_from_num`, becoming `slot_from_f64`: the single
    writer, including the leaf's five calls (vm.c:1869, 1873, 1876, 1927,
    1954), so a NaN the leaf computes is canonical too;
  - the JIT NaN bails (§4.3);
  - new `f64_bits`/`f64_from_bits` and buffer bits accessors;
  - builtins_buf.c `f64_from_bytes` and `f64_to_bytes`;
  - eigs_embed.c:339 (the host boundary; #1746 round 3, item 4).
- **N13 (refusal inside writers):**
  - builtins.c:907 `eigs_json_encode_value`;
  - ext_store.c's encoder: the #1746 residue is `store_nonfinite_scalar`
    (ext_store.c:278 on the experiment), which must be deleted in favour of
    refusal inside the encoder;
  - the byte encoders (`eigs_byte_arg`, which replaces `finite_num_to_byte`
    and `buffer_read_byte` in R1.6) and the `buf_to_pcm16le` quantizer;
  - every int conversion (`eigs_int_arg`, `num_to_i64_exact` callers);
  - the tape writers record, not refuse.
- **N14 (JSON):**
  - builtins.c:907 encode and 1406 `builtin_json_decode`, plus
    `eigs_json_parse_value`, `json_path` and `json_build`;
  - the ext_store.c record codec;
  - ext_http.c request/response JSON.
- **(A) (overflow raises, no wraparound):** the N3 and N4b sites; `sum`,
  `shared_incr`, the `add`/`subtract`/`multiply` scalar arms; the N9
  builtins provide explicit wrapping.
- **(B):** as N7; `type of` and the 54 consumer `type of ... == "num"` lines
  keep working.
- **T1 (tape v7):**
  - trace.h:32 `TRACE_FORMAT_VERSION`, 6 becoming 7;
  - trace.c:2817 `write_value_ptr`, 2836 `write_slot` and 2950
    `write_value_ptr_full`: ints as digits, floats in a form that always
    shows the kind (N6 repr), `inf`/`-inf`/`nan` in round 2;
  - trace.c:2284 `parse_value_p`: digits only give an int, anything else
    goes through strtod as a float;
  - trace.c:2194 and tape_read.c:155 (version refusal);
  - tape_read.c:368 (the step reader's `strtod`);
  - eigsdap.c;
  - docs/TRACE.md (bump plus the compat decision, #411);
  - the `O cfg` record (trace.c:1577-1584 writes `h_low`; tape_read.c:389
    reads it). O3 drops it in round 3;
  - the leaf evaluator is off while recording (`g_trace_hist`, vm.c:2505
    and vm.c:4255), so a tape always holds the generic path's values; the
    `trace` tier (§9.2) gates that the live leaf agrees;
  - the Done-when's "record twice and replay strict byte-identically" for
    int, float, inf and NaN programs: rows `T1.twice-int` (R1.3),
    `T1.twice-float` (R1.7, N6's text), `T1.twice-inf` and `T1.twice-nan`
    (R2.5). Each records one deterministic program twice, requires
    byte-identical tapes, and replays strict against the live (leaf-on)
    output.
- **O1-O4 (observer, round 3):**
  - eigenscript.c:698 `observer_slot_record_value`, 804
    `observer_slot_update_num`, the `obs_num_*` predicates (935-1193) and
    `compute_entropy_impl` (435), from which entropy is removed for numerics;
  - vm.c `obs_slot_observable` (1630);
  - **the routing of an int into the numeric channel, from R1.3 (when the
    first int exists), converted to a double for the distance until round
    3.** Two paths, both forced before R1.3 and both live in R1.3:
    - **an SMI**: the observe sites test `slot_is_num` first (D1, forced in
      R1.1): `CASE(OBSERVE_ASSIGN_LOCAL)` (vm.c:5189, its elided
      `unobserved:` path at 5202), `CASE(OBSERVE_NAME_POST)` (5431),
      `jit_helper_observe_assign_local` (1678-1684) and
      `jit_helper_observe_name_post` (1730). Each gains `slot_is_smi(s)` ->
      `observer_slot_update_num(e, slot, (double)smi)` (or the sample form);
      `obs_slot_observable` aborts on an SMI that reaches it (§2.5);
    - **a boxed int** (an int outside [-2^47, 2^47), or any int a lift
      boxed): `obs_slot_observable` answers true for any pointer, so it goes
      to `observer_slot_update(Value *)` (eigenscript.c:769), whose number
      arm (`newval->type == VAL_NUM`, :785) feeds the value channel and whose
      `else` ends the numeric trajectory (#861). R1.2's `VAL_NUM` rename
      forces that arm; it gains `VAL_INT` ->
      `observer_slot_record_value(s, (double)i)`. The same holds for the
      elided `observer_slot_sample_gated` (:851, its arm at :852) and for
      `compute_entropy_impl`'s exhaustive switch (:437), whose `VAL_INT` arm
      gives an int the entropy of its double;
    - the MAP row `O1.int-observed-numeric` (R1.3) pins both: an SMI and a
      boxed int (2^47 and up) must answer every observer readout exactly as
      their float twins do;
  - vm.c:5460 `CASE(INTERROGATE)` (`where`/`why`/`how`);
  - `builtin_observe`;
  - the `O cfg` record;
  - tools/observer_oracle/score.py (the IEEE mode and `--floor` from the
    oracle PR).
- **The leaf evaluator, arm by arm** (vm.c:1856-1971, scanner
  chunk.c:1072-1134; every arm is in §4.5):
  - `CONST` (1866), `NUM_ZERO` (1872), `NUM_ONE` (1875): N1, float
    literals only; the renamed writer `slot_from_f64` (N12); int literals
    are refused by the scanner (§2.7);
  - `GET_LOCAL` (1878), `LOCAL_DOT_GET` (1883): borrow any slot, an SMI
    included (§2.5, `guarded`);
  - `INDEX_GET` (1907): N5 (index exactness), Q2 (a buffer element is an
    f64); bails on an int index in round 1;
  - `ADD`/`SUB`/`MUL` (1933): N3, (A), N2's float half, #1079's underflow
    flag, N11 (`num_guard` goes in R2.2), N12 (canonical NaN through
    `slot_from_f64`); bails unless both operands are floats in round 1;
  - `RETURN` (1957): unchanged;
  - the gate `!g_trace_hist` (vm.c:2505, vm.c:4255): T1, and the `trace`
    tier of §9.2.

---

## 8. Round plan

Every commit builds, passes the full suite, and carries its own MAP rows.
"Unchanged" means a differential against the baseline binary captured
before the commit (the verify-and-fix rule), not "the suite passed". Every
meaning change lands in the commit that carries its token change, or is in
§2.7's token-less list with its gate. `phase2_check.sh --through <commit>`
checks each commit against exactly the rows that have landed (§9.2).

### Where the first int value appears: R1.3

No int VALUE exists before R1.3, and this is structural, not a promise:
- `make_int` is introduced in R1.3, so nothing earlier can call it;
- `slot_from_int` exists from R1.1 (the C slot test needs it), but until R1.3
  its only production callers are the canonicalizing writers of §2.1, which
  convert an existing `VAL_INT`, and none exists. `phase2_check.sh --through
  R1.2` checks this: it derives the callers of `slot_from_int` and
  `make_int` from the source and fails on any caller outside that list
  (the int-source check). A producer can also write the tag bits without
  calling the writer, so the check fails on `TAG_SMI` or the SMI bit pattern
  anywhere outside its definitions in `value_slot.h`, and its dynamic half
  runs the corpus on a `make smi-trap` build, where every slot classifier
  aborts on an SMI and `slot_from_int` aborts on any call (the R1.1 fix
  round, after the critic's plants P3-P5);
- the lexer produces only float literals until R1.3, and the tape cannot
  carry an int until v7 (R1.3).

**Every consumer of an int is converted AT R1.3**, either by code forced and
written earlier (R1.1, R1.2) that goes live, or by code R1.3 adds:

| consumer | converted by | how it treats an int at R1.3 |
|---|---|---|
| VM arithmetic, comparison, negation (N2, N3, N4b, (A)) | R1.1 forced the arms (`slot_as_double` deleted); R1.3 adds the int semantics | exact int64, overflow raises |
| `/` and `%` | R1.3 (transitional) | converted to doubles, today's semantics, until R1.4 |
| bitwise operators | R1.5 | exact int64 operands (#1740), int results and Lua 5.4 shifts |
| equality, ordering, hashing, the constant pool | R1.2 (forced arms) | by value across kinds (N2); the pool keys on kind |
| printing (`value_to_string`, f-strings) | R1.2a (the exhaustive switch) | exact digits, as today for small ints |
| `type of`, `num_type` | R1.2a (`val_type_name`), R1.3 (`num_type`) | `"num"`; `"int"` |
| containers | R1.2 (the four canonicalizing writers) | an SMI, or a box outside the SMI range (§2.1) |
| the observer | R1.1 (SMI sites, D1) and R1.2 (the boxed arm at eigenscript.c:785, the entropy switch) | the numeric channel, as a double until round 3 (§7) |
| the tape | R1.3: v7 writer and parser | ints as digits, floats marked as floats; a v6 tape is refused |
| the JIT | nothing to convert: its guards bail on an SMI or a `VAL_INT` box (§4.1), and its scanner refuses `OP_INT_*` | interpreted |
| the leaf evaluator | R1.1 (its arithmetic and index arms bail) | the generic path computes it |
| builtins | R1.2's number tests admit ints; most readers retain the bridge | a double until R1.6, except the exact `sort`/`sort_by` comparators and `json_build` text reader (§6); `json_path`'s exact text reader is also complete, awaiting decoder int production in R1.6 |
| JSON, store and db encoders | R1.2a (their `VAL_INT` arms) | exact digits |
| the embed API (`eigs_value_as_num`) | R1.2 (its forced `VAL_NUM` test) | converts to a double (Q3) |
| lint and the LSP | R1.3 (the AST payload rename) | the literal's kind |

### Round 1: the core model (Alt 1R)

1. **R1.1, the slot layer: the SMI exists, every slot reader is forced (no
   producer).**
   - Add `TAG_SMI`, `slot_is_smi`, `slot_from_int`, `slot_smi_val`,
     `slot_f64_value` and `slot_int_value` (§2.6).
   - The token changes: `slot_is_num` -> `slot_is_f64`, `SLOT_NUM_RAW` ->
     `SLOT_F64_RAW`, `slot_from_num` -> `slot_from_f64`; `slot_is_numeric`
     deleted; **`slot_as_double` deleted**. Its 15 calls are rewritten with
     an explicit int decision: the arithmetic and compare arms take their
     float fast path through `slot_f64_value` and send anything else to the
     slow path; the leaf evaluator's `INDEX_GET` and `ADD`/`SUB`/`MUL` arms
     bail on anything that is not a float. 223 sites first forced (§2.3a).
   - The D2/D3 dispositions (§2.5): `eigs_slot_ref`, `obs_slot_observable`,
     `slot_as_ptr` and `slot_as_heap` refuse an SMI (abort; `slot_as_ptr`
     in ASan and debug builds); `slot_type_name` gains its SMI arm.
   - `tools/phase2_check.sh` lands here with its calibration (§9.2).
   - Gates (a mechanical round, zero MAP rows): the compile errors, the C
     slot test (§2.5) and plant 1 (§9.3); the int-source check; language
     behaviour unchanged (differential over the suite's `.eigs` corpus).
2. **R1.2, the Value layer (behaviour-preserving; no builtin decision).**
   - R1.2a: `VAL_INT` appended; `VAL_NUM` -> `VAL_FLOAT`, `num_` -> `f64_`,
     `VAL_NUM_RAW`/`VAL_NUM_OFFSET` renamed, with deprecated aliases as the
     progress meter; `val_type_name(VAL_INT) = "num"`; **the `default:` arm
     of `eigs_json_encode_value` (builtins.c:998) deleted**, so
     `-Werror=switch` reaches the last switch that could absorb `VAL_INT`
     silently.
   - R1.2b-n: one commit per file group. Each forced site gets its final
     int arm (dead until R1.3), and a builtin's number test admits an int
     and normally reads it through the bridge (§2.7). The exact sorting and
     JSON text readers are completed here (§6), to avoid a later lossy
     conversion. The bridge's names are NOT touched; no behaviour changes
     before ints exist. 464 sites first forced.
   - The three reader arms scheduled with the Value kind are complete in
     R1.2i: `slot_type` types an SMI, `slot_view` exposes an exact int
     facade, and `slot_int_value` extracts a boxed int. None produces an
     int; R1.3 does not implement these arms a second time.
   - R1.2z: delete the deprecated aliases. A straggler fails to compile.
   - Gates (a mechanical round, zero MAP rows): the compile errors; the
     differential over the suite's `.eigs` corpus (identical to the
     baseline); the int-source check.
3. **R1.3, the flip: the first int values.** See the table above.
   - N1, with its token changes in this same commit: the lexer produces an
     int literal; the AST payload `num` and the token's `num_val` become an
     `EigsNum`; **`OP_INT_ZERO`, `OP_INT_ONE` and `OP_INT_CONST` are
     appended** (the four exhaustive OpCode switches; three new interpreter
     CASEs; the JIT and leaf scanners refuse them by their `default:`);
     `make_int` is introduced. `OP_NUM_ZERO`/`OP_NUM_ONE`/`OP_CONST` keep
     their float meaning in all three executors.
   - The exact `sort`/`sort_by` comparators and `json_build` reader written
     in R1.2 go live; `N2.sort-exact` is checked here, not R1.6 (§6).
   - N3 with (A), N2's exact cross-kind comparison, N4b `-x`, N7 `num_type`;
     EQ/NE's only bit fast path is "both SMI" (§2.1).
   - The JIT scanner refuses `BAND`/`BOR`/`BXOR`/`SHL`/`SHR`/`BNOT`/`MOD`.
   - **Tape v7 in this commit**: a v6 writer would print `3` for both kinds
     and replay would turn ints into floats. The float token marks its kind
     now (`3.0`); N6's repr replaces it in R1.7, still inside v7.
   - The remaining `eigs_int_unwired` placeholders are deleted, including:
     `slot_to_value` boxes an SMI with
     `make_int`, `write_slot` writes v7 digits, and `slot_from_int`
     boxes an int outside the SMI range (each R1.1 placeholder, 2.5).
   - The observer routes an SMI and a boxed int into the numeric channel
     (§7).
   - The `trace` tier (the leaf differential) and the tier witnesses gate
     from here.
   - Risks: JIT int loops leave the JIT (§3: +70% Ir on a counter loop),
     and the leaf stops computing int helpers; declare the CodSpeed baseline
     move first. Only the hosted `bench` job enforces the declarations in
     `tests/phase2/cost_expect.txt` (#2443). Each TSV row has five fields
     (`workload`, `tier`, `max_ci`, `recover_round`, `reason`). The job runs
     `bench/check_regression.sh --vs` in the merge queue and gets both tiers
     from `tools/phase2_cost.sh --declared all`. It compares declared rows
     against the named pre-number-model reference. A row fails above its
     maximum or more than 0.5 points below it (STALE). When a round recovers
     cost, lower the declaration to keep the next regression visible.
     Take the hosted delta plus 0.2 points and round up to 0.1. A maximum
     can be negative. Undeclared rows must stay within +5% of both the
     candidate base and the named reference.
     Declare only measured R1.3 costs with §3 as the reason and
     `recover_round=R5`, the JIT/leaf int fast-path round. Record each
     subsequent change with its measurement. For example, R1.6's int
     `range` alone removes 58% (jit) and 66% (off) of `scalar_loop`'s
     excess and raises 14 other rows by up to 44 points at R1.3.

     For a change that may affect cost, run `tools/phase2_cost.sh BASE CAND`
     by hand (#1826). Supply a fresh build of `origin/main` or the branch's
     merge-base with it, using the same host and toolchain as CAND.
     This measures the change's own cost, so the report reads no declarations
     and applies +0.3% to every row in both tiers. It exits 0 within the
     limit, 1 above it (listing every overrun), or 2 if comparison failed.
     CI already measures the same workloads in the hosted gate. Keeping this
     report manual avoids duplicating that work (principle 5). CodSpeed
     supplies profiles and trends.
     The observer oracle’s known-wrong capability
     verdicts are declared the same way (#1830): `tests/phase2/oracle_expect.txt`
     (`arm`, `row@checkpoint`, `predicate`, `recover_round`, `reason`) lists the
     32 `int64_count` verdicts R1.3 first measures, `recover_round=R3`, the round
     whose predicate definitions make `int64_count` its acceptance row.
     `make observer-oracle` and CI's lane pass it to `score.py --declared`; an
     undeclared wrong verdict fails, and so does a stale declaration (its verdict
     is right now, or was not examined). **Release condition:**
     `tools/phase2_cost.sh --final` must pass before the next release is cut, which requires both
     `tests/phase2/cost_expect.txt` and `tests/phase2/oracle_expect.txt` to be
     empty; the rows stay through the landing of #1776 (decision of 2026-11-19
     on #1758).
     Consumer hashes that relied on double rounding now raise
     ((A)); they move to the N9 wrapping builtins. The stdlib's own
     real-valued formulas must not: `tools/phase2_lib_diff.sh` (§9.5, #1848)
     runs every exported lib function with int arguments on the named
     pre-number-model commit (`tests/phase2/cost_reference.txt`) and the
     branch, from R1.3 in every round.
4. **R1.4, N4.** `//` (token, parser, `OP_IDIV` appended,
   `op_name`/`op_stack_effect`/obs marker/ABI test), `//=` beside `/=` (Q6),
   `%` floor modulo for ints and floats, int division by zero raises,
   `INT64_MIN % -1` is 0.
5. **R1.5, N8.** Bitwise operators on ints with Lua's shift rules.
6. **R1.6, the bridge deletion: every builtin's §6 semantics.** The bridge's
   21 tokens are deleted in per-file-group commits. Each commit moves its
   sites off the bridge and gives those builtins their final behaviour in
   that same commit (§2.7). The binding R1.6 plan splits the work as follows;
   a builtin's file is where its inventory C function is defined.

   | sub-round | work | table rows | MAP rows or mechanical gates |
   |---|---|---:|---|
   | R1.6a | No behaviour change: §2.6 readers except `eigs_geom_shape`; bounded and magnitude included; opt-in meter; pre-registered table and tool; round order and records | none migrate | mechanical: C reader test and table calibration |
   | R1.6b | Every LOSS row in any file, plus `builtins.c`'s other int-preserving rows | 46 | `A.sum-overflow-raises`, `A.tensor-scalar-overflow-raises`, `N5.range-fraction-raises`, `N5.store-key-fraction-raises`, `N10.partial-refused`, `N10.radix`, `N10.int-or-float`, `N14.json-path-int-exact`, `N14.decode-kinds` |
   | R1.6c | Remaining `builtins.c` (including `set_exit_code`); `builtins_host.c` (including `read_text`); `vm.c`'s builtin | 75 | `N5.substr-fraction-raises` |
   | R1.6d | Non-LOSS `builtins_tensor.c`, `builtins_buf.c`; re-decide `buffer_read_num` sites as f64, byte or index reads | 48 | `N5.gather-index-fraction-raises`, `N5.pcm16-byte-raises` |
   | R1.6e | `ext_gfx.c`, the Q7 readers and whole-shape `eigs_geom_shape` clipping (Liang-Barsky for lines) | 38 | `gate.N5.q7-readers`; table run |
   | R1.6f | Non-LOSS `ext_store.c`, `ext_db.c`, `ext_http.c`, `ext_net.c` | 19 | mechanical: table run |
   | R1.6g | N9's 77 new width-family builtins in `builtins_int.c`, Rust std oracle | +77 | `N9.wrapping`, `N9.checked-raises`, `N9.saturating`, `N9.unsigned-ops`, `N9.fround` |
   | R1.6z | Remaining bridge sites in runtime, containers, embed, trace, compiler and task; delete all 21 tokens and all helpers left without callers | none | mechanical: deletion compile and final full table |

   The pre-N9 rows summed to 233; R1.6g added 77 for a total of 310.
   S10-D2 later retires `proc_read_buf` from round c (c=76,total=309);
   sync11 retires one corpus row from c and five archived extension rows
   from d: current c=75,d=48,total=303.
   Its two frozen cases and dependent plants are explicitly retired in
   `tests/phase2/builtins/RULINGS.md` and `builtins_changes.md`; the unchanged
   `read_bytes_buf` case preserves the host-byte buffer f64 witness. Ruling R1.6a-D1 added `read_text`, already
   present in the R1.6a start (`1fd4422c`) through main's #1841/#1668, to
   round c: the original plan's c=75 and total=231 became c=76 and total=232
   at that import. Sync #5's R1.6-S2 adds main's `set_exit_code` to round c,
   so the pre-N9 counts became c=77 and total=233; `rm` had no table row and
   its deletion under R1.6-S1 does not change the counts.
   `tools/phase2_builtins.sh` derives and checks the sub-round by this rule. Every sub-round uses the table gate
   (§9.4); later builders add their completed round to
   `tests/phase2/builtins_landed.txt` in that commit. R1.6a leaves it empty;
   it migrates no builtin and its declaration is not required for later
   sub-rounds to advance the derived prefix. Its reader/table gates always run.
   The declaration and complete MAP row files together determine CI's
   `--through`, so a file that arrived early cannot advance it.

   **R1.6a meter.** `EIGS_R16_DEPRECATED(msg)` marks the 21 bridge tokens
   only with `make EIGS_PHASE2_METER=1`; ordinary builds have no deprecation
   attribute. The meter is a progress count, not a behaviour change.
   Native Make meter builds use the server-db and zlib profiles to include
   every capability. Counts below include emitted diagnostics per profile
   and the union of distinct file:line:column warning locations (a header
   location repeated across translation units counts once in that union).

   | File | server-db emitted | zlib emitted | Distinct locations |
   |---|---:|---:|---:|
   | `src/builtins.c` | 218 | 218 | 201 |
   | `src/builtins_buf.c` | 49 | 53 | 51 |
   | `src/builtins_host.c` | 38 | 38 | 37 |
   | `src/builtins_tensor.c` | 123 | 123 | 119 |
   | `src/compiler.c` | 1 | 1 | 1 |
   | `src/container.h` | 420 | 348 | 12 |
   | `src/eigenscript.c` | 21 | 21 | 21 |
   | `src/eigenscript.h` | 105 | 87 | 3 |
   | `src/eigs_embed.c` | 2 | 2 | 2 |
   | `src/ext_db.c` | 2 | 0 | 2 |
   | `src/ext_gfx.c` | 194 | 194 | 194 |
   | `src/ext_http.c` | 11 | 0 | 11 |
   | `src/ext_net.c` | 14 | 0 | 14 |
   | `src/ext_store.c` | 34 | 34 | 33 |
   | `src/task.c` | 5 | 5 | 5 |
   | `src/trace.c` | 1 | 1 | 1 |
   | `src/vm.c` | 80 | 80 | 67 |
   | **Total** | **1318** | **1205** | **774** |

7. **R1.7, the float text (N6) and N14's writers.**
   - Python-repr floats; ints as exact digits.
   - The constant dedup compares bits, so `-0.0` survives.
   - JSON writes floats with `.0`; #1762's writers (`store_json_encode`,
     `db_build_query`) go through the same N6 writer, unless #1762 landed on
     main first.
   - `src/freestanding/mini_fmt.c` and `mini_strtod.c` follow, gated by
     `make freestanding-libc-diff`.
   - This is the largest visible change: every golden that prints an
     integral float.
8. **R1.8, the embed API (Q3), lint/LSP type knowledge and docs.**
   `eigs_value_as_num` converts an int (like `lua_tonumber`);
   `eigs_value_new_int`, `eigs_value_as_int` (with a success flag, like
   `lua_tointegerx`) and `eigs_value_is_int` are added; `EIGS_TYPE_NUM`
   covers both kinds. Gate: `gate.N7.embed-int` (the embed smoke test), the
   executed doc fences (suite [89]/[90]) and the LSP and lint suite sections.
   Docs: SPEC, COMPARISON, README, llms.txt; the CLAUDE.md same-PR docs rule
   applies to the integration PR as a whole.

### Round 2: IEEE (N11-N14 remainder), on the experiment's evidence

1. **R2.1, canonical NaN at the single double writer** (`slot_from_f64`)
   **and the JIT NaN bails** (§4.3), while `num_guard` still keeps NaN out:
   memory safety first. A mechanical round (no program can make a NaN yet):
   the C slot test writes every tag-spelling NaN payload, and the #1746
   plant (a raw store) segfaults in `slot_incref`. Keep
   `max_normal_bits = EIGS_NUM_MAX`; its existing magnitude check already
   bails on NaN. NEG, comparison and CONST changes proceed with their
   removed-check plants. The ordinary 80-call STOP-R21-1 threshold fixture
   prints `false` in all three tiers (RULING R21-1; §4.3).
2. **R2.2, retire `num_guard`, `num_guard_named`, `EIGS_NUM_MAX` and the
   1e308 clamp** (74 sites, the leaf's included; 47 first forced here).
   Raise `max_normal_bits` to inf's bits with the clamp's retirement
   (RULING R21-1 / STOP-R21-1), and re-declare the ordinary threshold fixture
   as `true` in all three tiers in that same commit.
   `EIGS_STRICT` becomes an opt-in trap (state.c:62). `sqrt of -1` is NaN,
   `log of 0` is -inf, `x/0` is ±inf, `0/0` and float `x%0` are NaN. Q8:
   `sort`/`sort_by` order floats by IEEE `totalOrder` (NaN after +inf), and
   `min`/`max` propagate NaN. `values_equal_impl`'s identity shortcut
   excludes floats and extends the container reflexivity predicate to NaN
   floats, following §2.6a (R1.6z-D1/D2).
   Result/status checks preserve every IEEE bit; constructors and container
   transport do not raise or write status. Arithmetic producers retain sticky
   INVALID/OVERFLOW and the explicit strict trap. Native arithmetic bails at
   magnitude >= inf to let the interpreter publish that status/trap; this is
   an IEEE result fallback, not a finite numeric rail. All finite f64 values
   above 1e308 remain representable and eligible for native execution.
3. **R2.3, N13 refusal inside the writers:** the JSON encoder, the store
   encoder (delete the pre-walk `store_nonfinite_scalar`), the byte
   encoders and the int conversion. This removes the class #1746 chased for
   three rounds, rather than its instances.
4. **R2.4, N12.** `f64_bits`/`f64_from_bits`, buffer bits get/set, and a
   canonical NaN at the embed boundary.
5. **R2.5, tape `inf`/`-inf`/`nan` tokens; N6 non-finite printing;
   N14 `1e400` raises.** The original v7 numeric plan became v9 at sync
   #10; the encoding change now lands as v10 under TRACE's version-and-reject
   contract. Raw buffer NaNs retain their N12 payload through buffer-only
   `bits(<signed-int64>)` tokens; float NaNs use canonical `nan`. The public
   output scenarios already green on R2.4 remain invariants under R23-1;
   actual N-return decoding and fixed-decimal nonfinite formatting provide
   separate base-red proofs. JSON decimal overflow raises independently of
   strict mode; this does not change N1/N10's source/exponent float grammar.
   The planned F overflow witness is `fn-stop big MUL`, retaining R2.2's
   required infinity status fallback and its unchanged `inf` output.
6. **R2.6, the #1746 residue:**
   - the internal `(int)` casts the Q7 readers do not cover (the audio
     generators' `dur * rate`);
   - `net_send` continuing after a raise (ext_net.c:364);
   - `buf_to_pcm16le` with a NaN sample;
   - the `numerical_grad` waiver.

   Landed (R2.6): the population is every double-to-integer conversion the
   compiler emits (gimple `fix_trunc_expr` over every `src/*.c` TU, all
   extensions on, and `src/freestanding`: 46 sites) plus the 4 JIT-emitted
   `cvttsd2si` sites. The `at` line (truncated `8.5` to line 8; undefined for
   NaN, an infinity or out of range), the `when` ordinal's whole-number test
   (undefined cast) and the audio generators' sample count (truncated; Q7
   magnitude rounds) were fixed. `buf_to_pcm16le` (R1.6 `buffer_read_f64`),
   `net_send` (R1.6d-D1/R1.6f-D2: no valid prefix is sent) and the
   `numerical_grad_rows`/`_cols` waiver (#1889's entry selector snapshot: the
   in-loop index reads cannot fail, so the waiver's reason now holds by
   construction and the waiver ends) were already closed and are R23-1
   invariants.

### Round 3: the observer (O1–O4, #1580, #1752, #1830, #1419)

Design sub-round R3.0. It was written on `r3` @ `968d9fe4` (after R2.6's
acceptance) and rewritten in its design round 3 around **#1758's Round 3
pre-registration**:
- the protocol, #1758 comment 6430031838 (2026-10-26);
- its **amendment**, comment 6430139845.

The text of both is saved in the R3.0 outputs as
`preregistration-1758.md`.

Rulings that bind:
- **RULING R30-1** settles the six STOPs of design round 1;
- **RULING R30-2** (2026-11-03) sequences the round by the pre-registration;
- the design-round-2 rules (the travel bound, the W−1 path, the `top` test,
  the dropped `equilibrium` clause) are NOT part of the scheduled round.
  They are recorded below as an unscheduled candidate arm.

Other sources, in the order they bind:
- `docs/PRINCIPLES.md` §0–§3 and §5 (§1: "Best practice by default; depart
  only by measurement");
- #1758's O1–O4 and Done-when;
- #1754, with its corrections;
- #1667's decision record;
- #1830;
- #1752's 2026-10-19 decision;
- #1580's option C;
- #1419's 2026-10-01 owner decision (Option 1).

Questions the sources do not settle are the STOP items in the R3.0 report,
marked `(STOP-n)` here.

#### R3-0. The order: the standard measurement, then the device, then the language

The amendment's three ordered steps define the round, in this order.

1. **The standard measurement first: R3.0-I, the instrument PR.** It scores
   with standard metrics only (BA and FPR per predicate, with bootstrap CIs),
   with the textbook test STD_p as an arm. The raw-accuracy headline (499/600)
   is reported for continuity and decides nothing.
2. **Then the device: R3.1 is arm R3-STD.** The predicates start at their
   standard tests. In the amendment's words, R3's first commit "replaces each
   predicate's test with STD_p wherever STD_p beats the incumbent on the
   calibration set: today that is `converged` (93 vs 79), `stable` (85 vs 73)
   and `improving` (97 vs 92), with BA confirming each. The keyword, the
   window and the tape are unchanged." That commit is scored on H1 as arm
   R3-STD.
3. **Then the language.** Any further divergence from STD_p in a predicate is
   a separate arm R3. It "must beat R3-STD on H1 by the registered margin
   (+0.05 BA, lower CI bound above 0). Otherwise R3-STD ships for that
   predicate."

The pre-registration's **decision rule**, cited by number (its text is not
restated here). All six are computed on H1 only.
- **Rule 1 (standard parity):** for every p, the lower 95% CI bound of
  BA_p(R3) − BA_p(STD_p) is above −0.05.
- **Rule 2 (incumbent):**
  - `converged` and `stable` must improve on INC by +0.05 BA at the point
    estimate, with the lower CI bound above 0;
  - the other four predicates' lower CI bound must be above −0.02;
  - under the amendment, `converged` and `stable` are judged against R3-STD
    as well as INC.
- **Rule 3 (safety):** FPR_p(R3) ≤ min(FPR_p(INC), FPR_p(STD_p) + 0.02) for
  `converged`, `stable` and `equilibrium`, and FPR_diverging(R3) ≤
  FPR_diverging(INC).
- **Rule 4 (trivial floor):** BA_p(R3) ≥ 0.65 for every p.
- **Rule 5 (unit invariance):** zero flips on family-15 rows above the floor.
- **Rule 6 (existing gates):** `--floor` exits 0, and #1830's declaration
  list is empty.

The **outcomes**, the **LOO ablation**, the **stopping rule** (H1, at most
H2) and the **whole-population** posting apply as registered.

**The sub-rounds** (RULING R30-2 item 1):

| sub-round | deliverable | its gate | accepted when |
|---|---|---|---|
| **R3.0-I** | the instrument PR, built and blind-reviewed as its own round, landing on `main` and synced to the branch (spec below) | its own controls: positive control (a) `plants.py --selftest` red as today; (b) a planted constant-false build scores BA = 0.5 and fails the decision rule; (c) a planted window-4 build (`OBSERVER_WINDOW_N = 4`) loses ≥ 0.05 BA on `converged` against INC (on H-cal at R3.0-I; the registered (c) is on H1 at the reveal) | (a)–(c) hold, and ANCHOR and INC are scored on the calibration set under the new method beside the old raw accuracy |
| **R3.1** | arm **R3-STD**: O1 (distance signal; entropy removed from numeric bindings; #1830's exact-int signal mechanism), O4 (`where`/`why`/`how`), O2's definition alignments (NaN, ±inf), and STD_p for `converged`, `stable`, `improving`; the incumbent test unchanged for `oscillating`, `diverging`, `equilibrium` | the oracle with `--floor`, and decision rule 6 as written: no `oracle_expect.txt` line attributed to #1830 (or tagged `R3`) remains; `phase2_check --through R3.1`; the R3.1 plants | as a round: hosted CI and the floor, like every Phase 2 round, plus the MAP rows. The decision rules are applied at the single reveal (below) |
| **R3.2** | O3: the `O cfg` record without `h_low` | `phase2_check --through R3.2` | its row and plant |
| **R3.3** | #1580's scale experiment (registered 2026-10-26), as RULING R33-1 restated it on the branch before any data. The float twin of #1830 was withdrawn by the same ruling | the registered decision rule, measured on a Python port of the branch's classifier that was first proven against the binary; the oracle floor | done 2026-11-12: no tested rule met the criteria, the floor stays as R3.1 left it, and #1580's Done-when is reopened ("R3.3 and R3.4", below) |
| **R3.4** | #1419's `chaotic` (its oracle PR first) | #1419's Done-when as the owner fixed it | not built in Phase 2 ("R3.3 and R3.4", below); when it is built: the window-16 sweep, 3.56 pinned |

R3.1 and R3.2 can be accepted without R3.3 or R3.4 (confirmed by both design
critics).

**One reveal, at R3.3's final SHA** (RULING R30-4 item 8):
- **The subject.** R3.1 + R3.2 + R3.3 form Round 3's subject. The LOO
  mechanisms include #1580's scale rule, which is R3.3's, so the subject
  cannot be scored before R3.3 lands. R3.3 ended without a change to the
  classifier, so the subject's observer is the one R3.1 and R3.2 built, and
  R3.3's final SHA is the commit that records the experiment.
- **Acceptance as rounds.** R3.1 and R3.2 are accepted as rounds by hosted
  CI and the floor, as every Phase 2 round is, and R3.3 by its own gates.
- **The decision rules.** The pre-registered rules 1–6 are applied once, at
  the reveal, before #1776 merges. `S_H` is the first drand round after
  R3.3's final SHA is posted.
- **R3.4 is not scored by H1.** `chaotic` is a new predicate, outside the six
  that H1 judges, and is accepted on #1419's Done-when. It is not built
  before the landing ("R3.3 and R3.4", below).
- **The referee.** The reveal is run from `main`, by the driver that R3.0-R
  landed there (#2339). RULING R30R-9 item 4 has R3.3 name it by its hashes,
  the five of #2339. Four are files under `tools/observer_oracle/` on `main`:
  - `reveal.py`:
    `b002d937cf5faf286e391cb0a0e0e2c69baff0d860149763909aa9b2c882bc35`;
  - `reveal_selftest.py`:
    `9180c7330e5b2ed6bf5451d5a8e97da7a8986d03783e61a654b55b28d6d94e2d`;
  - `reveal_fixtures.json`:
    `c6b4727e279d00bd96795ae1d7c658d09819aed68c7f42336b2afbf440e7298c`;
  - `reveal_commitment.json`:
    `18aa162928e39580468cc77bdca1dde913dd9e5fc72f4706d062de324f63f269`.

  The fifth is the selftest's row in `tools/selftests.d/` on `main`. That
  file was `2c818e156dac951429622dfac16e7e81b46b5190edeeac22b46d70c6ee35c2bb`
  at the landing (`2bd6356b`) and is the same at `main`'s `e5556702`. It
  changes when any other row is added, so the row is also named by itself:
  its one line, with its newline, is
  `41b881eee172cfc14a90ef839232cd792e3c9c43c251ada185f7f4f77736cc28`.

  The four files are not on this branch, and this branch's
  `tools/selftests.d/` does not hold that row. Tags keep the reveal's
  commits fetchable after the branch is merged (R30R-9 item 3):
  `phase2-r3-std` is the registered R3-STD, and R3.3's final commit is
  tagged `phase2-r3-final` once it is on the branch.

**The LOO mechanisms and the sub-rounds that build them:**
- **O1** (the distance signal, entropy removed): R3.1.
- **#1830's int path:** R3.1, at the signal. Its float twin was withdrawn
  (RULING R33-1, section 6).
- **O2's definition alignments:** R3.1.
- **#1580's scale rule:** R3.3's experiment adopted none. The subject keeps
  the floor that R3.1 routed through `obs_floor_scale`, so in this mechanism
  the subject and R3-STD do not differ.
- **Conservative `converged`:** #2724 tracks the unscheduled candidate arm
  described below (RULING R30-3 item 3).

The LOO table below is the model's, on the calibration corpus. The registered
LOO runs on H1 at the reveal, for every p where |BA_p(R3) − BA_p(INC)| ≥ 0.02.

#### R3.0-I. The instrument (the spec its builder is briefed from)

The instrument extends `tools/observer_oracle/`. It reuses these files as they
are, or with the additions named:

| file | used for |
|---|---|
| `gen.py` | generators |
| `certify.py` (sympy, offline) and `derive.py` | labels, with blind manual blocks |
| `corpus.json` | the calibration set: sha256 `317531993699d714312a2799ae7d0321a8c370713d29dd631d8028033a9383b0` at `dffac840`; 71 rows, 63 runnable without the capabilities |
| `labels.json` and `certificate.json` | |
| `score.py` | the four execution arms, the opcode and tier witnesses, the FINDINGS gate (the negative control's "four arms agree"), `--floor` and `--declared` |
| `reference.py` | the REF arm, and the parts STD_p cites |
| `plants.py --selftest` | positive control (a) |
| `build_anchor.sh` | the ANCHOR build |
| `ci_lane.sh` | the CI lane |

**What it adds:**

1. **`standard.py`.** STD_p and STD′_p for every predicate, each with a
   citation line verified against its source. Primary arm first; the ′ arms
   are reported and do not decide.

   | p | STD_p (primary) | STD′_p (reported) |
   |---|---|---|
   | `converged` | windowed Cauchy: window diameter ≤ τ, τ = 1e-3·max(\|x\|, 1e-3) (as reference.py) | `numpy.isclose(x_k, x_{k−1}, rtol=1e-3, atol=1e-6)` for every step in the window (patience 10) |
   | `stable` | settling band at 2%: window diameter ≤ 2·0.02·max(\|mean\|, 1e-3) | the 1% band (reference.py) |
   | `improving` | Keras EarlyStopping `mode='min'`, patience = the window: min(newer half) < min(older half) − 1e-3·max(\|best\|, 1e-3), plus reference.py's bounded approximation | PyTorch ReduceLROnPlateau defaults (threshold 1e-4, relative) |
   | `oscillating` | Hardy's complement (reference.py) | the turning-point test (reject iid at α = 0.05) |
   | `diverging` | Mann–Kendall (two-sided, α = 0.05, on the window's 11 values) AND step ratio ρ ≥ 1 | reference.py |
   | `equilibrium` | constant within 4·DBL_EPSILON·(1 + \|x\|), OR all three NIST 6.4.4.2 checks: no Mann–Kendall trend (α = 0.05), no F-test variance change between halves (α = 0.05), no repeating period (`_periodic`) | ′: KPSS level-stationarity (α = 0.05); ″: CUSUM (reference.py) |

2. **The trivial and persistence arms.**
   - **C0:** constant false.
   - **C1:** each predicate's calibration majority class.
   - **PERSIST** (settled predicates only): settled if max|Δx| <
     θ·max(|x|, 1e-3), with θ fitted on calibration over the grid
     10^{−5, −4.5, …, −1}.

3. **Metrics.**
   - BA_p, with a 95% cluster-bootstrap CI over rows: 10,000 resamples, the
     seed logged. **Paired** (RULING R30-4 item 9): each resample draws the
     same rows for every arm, and the CI that decision rules 1 and 2 read is
     the 2.5th/97.5th percentile of the per-resample difference
     BA_p(arm A) − BA_p(arm B), not a comparison of two per-arm CIs.
   - FPR for `converged`, `stable` and `equilibrium` (false-settled) and for
     `diverging` (false alarm).
   - Secondary: raw accuracy; the report label's accuracy (derived by the
     canonical priority); the family-15 unit-flip rate; forecast accuracy for
     the settled predicates (moved less than ε over the next 40 steps?).
   - Run order: a logged-seed shuffle of (arm, row).
   - Output: the confusion matrix per arm × predicate × family, and every
     disagreement, on calibration and H1.

4. **The 16 family generators**, with the registered parameter ranges, as
   new `gen.py` kinds where a closed or recurrent expression does not
   suffice. Families 8, 9, 10 and 16 are stochastic.

   | # | family | parameters |
   |---:|---|---|
   | 1 | geometric decay to a nonzero limit | a ∈ (0.3, 0.995) |
   | 2 | p-series partial sums | p ∈ (1.05, 3) |
   | 3 | power-law divergence c(n+1)^p | p ∈ (0.05, 0.95) |
   | 4 | polynomial runaway | p ∈ [1, 3] |
   | 5 | damped sinusoid | |
   | 6 | sampled sinusoid | period P ∈ (2.5, 40) samples |
   | 7 | period-k cycles | k ∈ {3, 5, 6, 7, 8, 12} |
   | 8 | iid uniform noise | relative amplitude ∈ {1e-9, 1e-5, 1e-3, 1e-1, 10} |
   | 9 | AR(1), uniform innovations | φ ∈ (−0.9, 0.9) |
   | 10 | random walk, uniform steps | |
   | 11 | alternating contraction | |
   | 12 | alternating runaway n^p + c(−1)^n | |
   | 13 | settle, kick, resettle | |
   | 14 | large-magnitude counters | x0 ∈ {1e6, 2^40, 2^50, 2^53}, float and int64 |
   | 15 | unit-scaled copies (×1e-3, ×1e3) of 10 rows from the other families | |
   | 16 | modulated decays and runaways (#1891) | |

   - **Draw sizes.** Deterministic families: 8 draws × 3 checkpoints (early,
     middle, late; each at least the regime index + 10). Stochastic families:
     4 parameter draws × 10 seeds × 3 checkpoints.
   - **The `float_count` rows of #2326** (family 14's float arm) are
     certified already in a scratch copy, and go into family 14's draw.

5. **The split.**
   - Families 14 and 15 are always held out.
   - `S_split = 1600219665266993132` draws 4 of the other 14 as **H-cal**,
     generated and released with the PR. The remaining 12 (with families 14
     and 15) form **H1**. The draw is fixed as code (RULING R30-4 item 7):

     ```python
     H_cal = random.Random(1600219665266993132).sample([1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 16], 4)
     ```

     The list is in ascending order, with Python 3 `random` semantics. The
     instrument pins the Python version that runs it (the exact version
     string goes in the PR's manifest).
   - The PR posts the H1 family list, the generator's sha256 and the exact n
     that follows from `S_split`.

6. **The drand commitment.**
   - `S_H` is the randomness of the first drand mainnet round
     (`api.drand.sh`) published AFTER R3's final SHA is posted on #1758. That
     SHA is **R3.3's final SHA** (RULING R30-4 item 8).
   - The reveal script fetches that round and derives H1's draws from it and
     the posted generator. Anyone can recompute it, and no one sees H1 in
     advance.
   - Labels for H1 are produced at the reveal by `certify.py`/`derive.py`,
     with manual blocks reviewed blind, and committed with their sha256 posted
     beside `S_H`'s round number.

7. **Scoring ANCHOR and INC** (v0.46.0 `4a3a5c19` and v0.47.0 `3d8a14b4`) on
   the calibration corpus and H-cal under the new method (BA, FPR per
   predicate), posted beside the old method's raw accuracy (INC 499/600). INC
   is scored on H1 only at the reveal.

8. **Controls as R3.0-I's own acceptance.**
   - (a) `plants.py --selftest` red.
   - (b) A planted constant-false build: BA = 0.5, and it fails the decision
     rule.
   - (c) A planted `OBSERVER_WINDOW_N = 4` build loses ≥ 0.05 BA on
     `converged` against INC. It is shown on H-cal at R3.0-I, and its
     registered form on H1 at the reveal.
   - **The A/A, at the reveal:** INC scored in CI and again by the blind
     critic on another machine must give byte-identical tables. The critic's
     own script recomputes the decision table from the raw log.
   - If (b) or (c) fails, the run is void, the instrument is fixed, and step 1
     is repeated.

9. **A "Deviations from the pre-registration" section** in the PR. It holds
   every departure, posted before the reveal: D1 and D2 (below, RULING
   R30-3), and any later one.
10. **Review the `ieee_nan_recover@13` label under #1754's NaN rule** (R30-3
    item 2). If the label stands, its declaration in `oracle_expect.txt`
    (re-tagged by R30-4: the windowed band's limit) is the documented
    limit.

#### R3.1 is arm R3-STD

**The signal (O1).**
- The numeric classification signal is the step between two observed
  assignments: Δv, and the relative step `Δv / max(|v|, |v_prev|, scale)`.
  This is what the value channel already holds.
- Entropy is no longer computed or stored for a numeric binding, on any path
  (the writer table below).
- The window keeps W = 10 steps (W + 1 values) and gains one ring: an exact
  flag per step.
- The entropy channel is unchanged for strings, lists, dicts, buffers and
  text builders (#861). `h_low` stays its compiled-in constant, and
  `get_observer_thresholds` keeps returning `[dh_zero, dh_small, h_low]`.

| pair (v_prev, v) | raw step Δv | exact? |
|---|---|---|
| float, float | `v - v_prev` in binary64 | no |
| int, int, and the difference fits int64 | the exact int64 difference (Q5) | yes |
| int, int, difference outside int64 | `(double)v - (double)v_prev`, rounded: INT64_MIN → INT64_MAX is 2^64 = `1.8446744073709552e+19`, from the exact 18446744073709551615 | no |
| int and float, either order | `(double)v - (double)v_prev` (N3) | no |

**#1830's int path, a signal mechanism** (R30-2 item 3). In one sentence:
*an exact int64 step carries no rounding, so when every step in the window is
exact (the mechanism is decided per window), the incumbent raw tests use a
noise floor of 0 and the settled tests compare the window against the
absolute tolerance `rtol·scale` (1e-6 for `converged`, 2·0.01·1e-3 for
`stable` under D1), so an exact int window settles only when it is
constant.*

| row | predicate | label | today | R3-STD with the mechanism | R3-STD without it (LOO) |
|---|---|---|---|---|---|
| `int64_count`@10, @60 | `converged` | false | true | false | true |
| | `stable` | false | true | false | true |
| | `diverging` | true | false | true | false |
| | `equilibrium` | false | false | false | false |
| | `improving`, `oscillating` | false | false | false | false |
| `int64_swing`@60 | `oscillating` | true | true | true | true (its step does not fit int64, so it is inexact either way) |

The mechanism costs no floor key: R3-STD without it loses exactly the same 2
keys as with it (below). Int64 verdicts: 18/18 with it, 12/18 without. A
down-counter from 2^53 by −1 reads `diverging` with no other predicate true.

**The definition alignments (O2, #1758 O2, #1746).**
- **NaN current value:** every predicate is false, and `report` is
  `"undefined"` (R30-1 item 6).
- **±inf current value** (Hardy §60, §62): `diverging` iff no infinity of the
  opposite sign is among the window's W + 1 values; otherwise `oscillating`.
  The rest bands and `improving` are false.

**The predicates after R3.1:**

(Round 3's design, as built. The reveal of 2026-11-18 (#1758, RULING R30R-2;
the tag `phase2-r3-reveal`) shipped `improving`, `oscillating` and
`diverging` from this table and kept the incumbent's tests for `converged`,
`stable` and `equilibrium`; #2407 restored v0.47.0's `converged` and `stable`
on the branch's observations. `docs/PREDICATES.md` states what ships.)

| predicate | its test after R3.1 | signal | MAP rows |
|---|---|---|---|
| `converged` | **STD_converged**: full window of W + 1 finite values; window diameter ≤ τ(x), τ = 1e-3·max(\|x\|, 1e-3) (the windowed Cauchy test, as reference.py `converged`); an all-exact window uses τ_abs = 1e-6 | O1 + the int mechanism | `O2.int-counter-2p53`, `O2.int-down-counter-2p53`, `O2.harmonic-not-converged`, `O2.inverse-growth-not-converged`, `O2.counter-pause-not-converged` (invariant) |
| `stable` | **STD′_stable, reference.py's `stable` exactly** (Deviation D1, RULINGs R30-3 and R30-4 item 3): full window of finite values; the window fits a ball of radius β about its MIDRANGE, `hi/2 − lo/2 ≤ β`, β = 1e-2·max(\|hi/2 + lo/2\|, 1e-3) (the 1% band #1754's labels use; not mean-centred: 20 × 100.0 then 98.01 reads false, as reference.py does); all-exact: diameter ≤ 2·0.01·1e-3 | O1 + the int mechanism | `O2.int-counter-2p53`, `O2.int-smi-alternating` (invariant) |
| `improving` | **STD_improving with Keras EarlyStopping's own running best** (Deviation D2, RULINGs R30-3 and R30-4 item 2): `best` is a running scalar with the registered relative min_delta, 1e-3·max(\|best\|, 1e-3). (a) A non-finite value is never a best: until the first FINITE value there is no best, and that value is the baseline (the `loss = inf` start idiom). (b) The baseline is never itself an improvement. A later value < best − min_delta is an improvement and becomes `best`. True iff the last improvement is within the last W steps (patience = the window), AND (c) the window holds no non-finite value (reference.py's finite-window rule), AND not diverging (reference.py's) AND not expanding on a full window (reference.py's bounded approximation) | O1 | `O2.report-noisy-loss`, `O2.noisy-loss-improving-count` |
| `oscillating` | **incumbent, unchanged:** `obs_num_oscillating` (eigenscript.c:1456): `obs_num_rel_oscillating` or `observer_slot_raw_oscillating` or `obs_num_bounded_oscillating`; the int mechanism's zero noise floor applies | O1 + the int mechanism | `O2.inf-alternating-oscillates`, `O1.unobserved-jit-sample`, `O2.int-smi-alternating` (invariant) |
| `diverging` | **incumbent, unchanged:** `obs_num_diverging` (eigenscript.c:1463), `observer_slot_raw_diverging`; the int mechanism's zero floor applies | O1 + the int mechanism | `O2.int-counter-2p53`, `O2.int-down-counter-2p53`, `O2.inf-diverging` (invariant) |
| `equilibrium` | **incumbent, unchanged:** `obs_num_equilibrium` (eigenscript.c:1565), #1899's one-direction guard and the `raw_oscillating` exclusion included | O1 | `O2.nan-all-false` |

**`report`'s ranking is UNCHANGED** (R30-2 item 6): `oscillating → diverging
→ improving → converged → equilibrium → stable → moving`, plus
`"undefined"` at NaN.

**Score of THIS configuration** (`out/r3/model/std_model.py`: the port
`cur_model.py`, which agrees with the branch binary on 708/708, plus O1 + the
int mechanism + the three standard tests with Deviations D1 and D2 + the
alignments; scored as `score.py` scores):

| configuration (72-row corpus, D3) | floor keys lost /468 | all /702 | non-cap /600 | ieee /84 | int64 /18 | conv /118 | stab /118 | impr /118 | osc /116 | div /116 | equi /116 |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| today (the port) | 0 | 592 | 503 | 77 | 12 | 96 | 89 | 110 | 98 | 96 | 103 |
| `reference.py` | 28 | 585 | 498 | 77 | 10 | 109 | 100 | 115 | 97 | 99 | 65 |
| **R3-STD (with D1, D2)** | **0** | **636** | 535 | 83 | 18 | 111 | 102 | 118 | 100 | 102 | 103 |
| the pre-registration's primary wording (2% band, half-window best) | 2 | 630 | 529 | 83 | 18 | 111 | 99 | 115 | 100 | 102 | 103 |
| D1 only | 1 | 633 | 532 | 83 | 18 | 111 | 102 | 115 | 100 | 102 | 103 |
| D2 only | 1 | 633 | 532 | 83 | 18 | 111 | 99 | 118 | 100 | 102 | 103 |
| LOO: without the int mechanism | 0 | 630 | 535 | 83 | 12 | 109 | 100 | 118 | 100 | 100 | 103 |
| LOO: without the alignments | 0 | 630 | 535 | 77 | 18 | 111 | 102 | 118 | 98 | 98 | 103 |
| LOO: incumbent tests (O1 + int + alignments only) | 0 | 604 | 503 | 83 | 18 | 98 | 91 | 110 | 100 | 102 | 103 |

- **The floor: R3-STD keeps all 468 keys** with Deviations D1 and D2. The
  pre-registration's primary wording loses 2: `alt_series_ln2@60 stable`
  under the 2% band, and `quasi_2@300 improving` under the half-window best.
- **What R3-STD gains.** It removes 44 of today's 110 disagreements and adds
  none.
- **What still stays wrong.**
  - Recovery latency remains a documented limit of the windowed band test.
    D6 changed `ieee_nan_recover@13 stable` from true to false because the
    NaN remains inside the observer's W + 1 input values. Those four arms
    need no declaration: R3.0-I already removed them, and R3.1 leaves
    `oracle_expect.txt` empty. The model gives:

    | row | last non-finite index | out of the window from | D1 `stable` first true | `converged` first true |
    |---|---:|---:|---:|---:|
    | `ieee_nan_recover` | 3 | 14 | 20 | 24 |
    | `ieee_inf_recover` (the NaN-free twin) | 2 | 13 | 19 | 23 |

    These timings describe certification latency; they are not wrong
    verdicts against the D6 labels. No recovery line is re-tagged or
    attributed to #1830. Decision rule 6 sees zero declarations.
  - D2/report ranking can keep a certified geometric tail labelled
    `improving`: for `x_k = 1024/2^k`, update40 has both `converged` and
    `improving` true, hence reports `improving`. This is a reveal residual,
    not a ranking change. The scale floor matters: the last improvement is
    update31, so at41 D2 expires and the report is `converged` (R31 round4).
  - `harmonic@2000 converged` is STD_converged's documented limit (R30-3
    item 3; the candidate arm below).

#### Deviations from the pre-registration

Recorded under the pre-registration's own clause ("any change to this text
after it is posted goes in a Deviations section before the reveal") by
RULING R30-3 (#1758). R3.0-I's PR carries them in its own Deviations section
before it lands.

| # | registered | deviation | reason | modelled effect (calibration corpus) |
|---|---|---|---|---|
| D1 | STD_stable = the 2% settling band; STD′_stable = the 1% band (reported) | `stable` is the registered STD′_stable, which is reference.py's `stable` EXACTLY: the window fits a ball of radius β = 1e-2·max(\|centre\|, 1e-3) about its midrange centre (hi + lo)/2 | It is the band #1754's labels use (`stable`'s band β = 1e-2·max(\|L\|, 1e-3), "the observer's coarse dh_small tier"). The 2% band answers a coarser question than the label asks and loses `alt_series_ln2@60 stable` (window diameter 0.0192 ≤ 0.0278, while \|x − ln 2\| = 0.0081 > 0.0069). The centre is reference.py's midrange, not the mean (R30-4 item 3) | `stable` 99 → 102 of 118; floor key `alt_series_ln2@60 stable` kept; midrange against mean moves no corpus verdict |
| D2 | STD_improving: min(newer half) < min(older half) − min_delta (reference.py's approximation of Keras) | `best` is Keras EarlyStopping's own running best with the registered RELATIVE min_delta, plus three rules: (a) a non-finite `best` is "no best yet", so the first finite value becomes the baseline; (b) `improving` is false while the window holds a non-finite value (reference.py's finite-window rule); (c) the baseline x₀ is never itself an improvement (Keras' `baseline` argument) | It is the cited standard itself, not a novel rule: EarlyStopping keeps `best` across epochs, while the older-half minimum is reference.py's window approximation, which cannot see a lower best earlier in the history and loses `quasi_2@300 improving`. Keras' literal defaults do not fit the registered question. With best starting at +inf (so x₀ counts as an improvement) the model loses 3 floor keys (`modulated_decay_094@7`, `modulated_runaway_minimal@7`, `short_const@5` `improving`; 631/702). With Keras' absolute min_delta = 0 as well, it loses 20 (614/702). Rule (a) keeps the `loss = inf` start idiom right: Keras' absolute min_delta never computes inf − inf, but the relative one would, and then no value would ever improve | `improving` 115 → 118 of 118; floor key `quasi_2@300 improving` kept; (a)–(c) move no corpus verdict. Probes: `[inf] + 100·0.8^k` now reads `improving` from @11, the first full finite window (before (a) it read false at every checkpoint). A decreasing loss with a NaN at 10 reads false at @10–@20 (before (b) it read true) |
| D3 | the calibration set is `corpus.json` sha256 `317531993699d714312a2799ae7d0321a8c370713d29dd631d8028033a9383b0` at `dffac840` (71 rows) | re-pinned to the tree's `corpus.json`, sha256 `e3f5e94e97bd28972480977a5ff21173221e878ab784abc7f4ed5459bedfefe4` (72 rows) | The added row is `ieee_nan_recover` (#1765/#2036), which pre-dates Round 3. Every model figure in this section is on that 72-row corpus | every `/702` figure here is the 72-row corpus's |
| D4 | REF is "reference.py as on main (sha256 prefix 11de2a0191b25086)" | re-pinned to the tree's `reference.py`, sha256 `fa74d83f23422f5ddee9b30dc0f133417f98d9d8e7f9806151233d9e18ca1993` | The change is a docstring (#2139, 2026-10-28). R30-1 item 4's report-only amendment (the exact-int floor, the inf sign rule) moves REF again, and R3.0-I pins that version in its own Deviations entry | none on any verdict |
| D5 | control (c): a window-4 build loses ≥ 0.05 BA on `converged` against INC | (c1) the window-4 build must FAIL the decision table; (c2) margin resolution is shown by STD `converged` with its tolerance scaled (`judge.py --tol-converged`): ×100 is tried first, then ×0.01 | On the calibration labels a window-4 build certifies a settled tail earlier and gains BA (−0.059 [−0.135, 0.007] on H-cal), while rules 2 and 3 still reject it. A tolerance change does not depend on checkpoint timing. ×100 gained BA, so ×0.01 is the recorded arm (RULING R30I-1 item 1) |  |
| D6 | the labeller's NaN window for `converged`/`stable` is [n−9, n] (10 values) | [n−10, n], the observer's W + 1 = 11 values | The labels must ask about the window the observer holds. One label moves: `ieee_nan_recover@13 stable`, true → false. `floor.json` re-derived under the same anchor is byte-identical (RULING R30I-1 item 3) |  |
| D7 | rule 5: zero flips on the family-15 rows above the floor; family 15 copies 10 rows of the other families | rule 5 is evaluated only when every declared family-15 copy is compared (examined == declared > 0), else NOT EVALUATED and the table INCOMPLETE. Family 15 draws its 10 bases from the other H1 families' own generators and keeps only a base that stays ≥ 10 in magnitude over its whole run, so every ×1e-3 copy clears the 1e-2 floor (the bases are scored rows too) | Rule 5 printed PASS on zero comparisons, and on the frozen draws most H1 seeds had no base above the floor (12 of seeds 1–30 had none). A pool of existing rows held fewer than 10 such bases on 11 of seeds 1–500 (RULING R30I-2 item 1) |  |
| D8 | family 8: 4 parameter draws × 10 seeds, amplitudes {1e-9, 1e-5, 1e-3, 1e-1, 10} | the five draws are the five amplitudes, × 8 seeds (40 rows) | Four draws over five amplitudes never covered all five (RULING R30I-2 item 2) |  |
| D9 | the population is the rows every runtime arm runs | every row stays. A runtime arm without a row's capability (INC: int64, ieee) has no reading there. Rule 2 against INC is NOT EVALUATED on those rows (each comparison is paired on the rows both arms read, and the count left out is printed). Rules 1, 3 and 4 use all rows the subject reads; rule 6 remains the #1830 gate | Otherwise `f14_7`, #1830's own int64 row, left every arm's population because INC lacks int64 (RULING R30I-2 item 4) |  |
| D10 | arms are binaries | a runtime arm is pinned by recipe: the manifest records (source SHA, recipe id, binary sha256). `recipe_id` is the sha256 of the build recipe (`tools/observer_oracle/build_arm.sh`, or `build_anchor.sh` for the anchor), which builds a commit's own files with `make build`. Verification matches source SHA and recipe id; the binary sha256 is printed as information. An arm with no recipe stamp is pinned by its binary sha256 | The across-machine A/A cannot share binary hashes (another toolchain builds other bytes) (RULING R30I-3 item 3) |  |
| D11 | (not stated) | the subject must have every registered capability: a subject arm lacking int64 or ieee FAILS rule 6, and rules 1, 3 and 4 are NOT EVALUATED for it, with the reason printed | A subject that reads fewer rows must never be advantaged. Without this, a subject that lost int64 would never be scored on #1830's own row (RULING R30I-3 item 4) |  |
| D12 | R3-STD = each predicate's test replaced by STD_p; keyword, window and tape unchanged. | R3-STD computes STD_p's tests on the exact-aware signal (#1830's int path, decided per window): a window of all-exact int64 steps uses a noise floor of 0 in the raw tests and the absolute tolerance `rtol·scale` in the settled tests. | Rule 6 (#1830's declaration list empty) binds every subject arm including R3-STD, and STD_p on a float signal cannot satisfy it (int64 verdicts 12/18 against 18/18; an exactly incrementing counter is not converged). The signal is the measurement device; the test is unchanged (R30-2 item 3). | Two keys per predicate on the 72-row corpus: `int64_count`@10 and @60 × {`converged`, `stable`}, four keys total, R3 false and STD/D1 true. (RULING R31-1 item 2.) |
| D13 | The stepper fixture halves 1024 forty times and expects the end label `converged`. | Use `x is 1 + x / 2` for the witnessed flip; retain halving at40/41 as residual coverage, and compare every tape label with live `report`. | D2 and unchanged ranking put `improving` before `converged`; the nonzero-limit fixture expires D2 at30 and certifies at29. | No calibration or H-cal verdict/label change; consumer expectation coverage only. |
| D14 | Consumer golden `iLambdaAi__test_report_alignment.out` expected `moving` for RA1/RA4. | Re-pin those two reports to `improving`; SHA256 `83b4e5580d18df29d88767eaa3f8c4347850584932fa4dbf8cdc44a62e0b3f34` → `cf856c3cc6df9be3bea33766b4197b9a09a6ae9ad7d4d029039b004386d93072`. | D2 takes 1000000 as baseline and0.5 as new best. RA4’s return to1000000 is not improvement but is within W of that best; unchanged ranking selects improving. Program/provenance pin unchanged. | No calibration or H-cal verdict/label change; two consumer golden lines. |
| D15 | The vendored halting-descent program must retain its c8/upstream text; three substituted title strings remained after the earlier restoration claim. | Restore the entire program byte-for-byte and re-pin exactly its three printed titles; golden SHA256 `f54312c00e3f57a41f82df41badf84b1d4ca1e31b96d7367925b93955964168a` → `c966585195e938360a76388eb8e80065d148f5b138a207e6b82e3b4a57800680`. | R31-4 requires source identity. The three literal prints restore historical upstream wording; count109, report `diverging` and numeric readouts do not change. The earlier ledger claim covered computation only and was false as a byte-restoration claim. | No calibration/H-cal or decision-rule change; three consumer title lines. |

D5–D11 above are copied unchanged from the instrument's R3.0-I deviations
in [PREDICATES.md](../PREDICATES.md#how-round-3-is-judged-1758), citing
R30I-1 through R30I-3; R30I-4's pinning and exact-rational details remain
there too. Their modelled-effect cells are intentionally blank where the
instrument table has no such column.

Under RULING R31-1 (2026-11-04), the R3-versus-STD/D1/D2 parity check is
per key: the differing set must be exactly those four D12 keys, each printed
with both verdicts, examined == declared == 4. A fifth or missing key fails.
Aggregate converged FP 6→4 / TN 118→120 and stable FP 14→12 / TN 102→104
are consistent with that set, while improving is identical; aggregate cells
are not the proof. The registered LOO arm "R3-STD without the int path" is
scored on H1 beside R3-STD, so the strict reading of the amendment has its
comparison. No decision rule changes. Frozen `standard.py`, `reference.py`,
the instrument and the labels are unchanged.

Together, on the 72-row corpus: 0 floor keys lost, 636/702. D1 and D2 come
from the registered text (the STD′ arm and the cited source), D2's (a)–(c)
from R30-4, and none is a rule invented here.
- These are the model's numbers. R3-STD's decision is H1's.

#### O1, O4 and the writers (unchanged from design round 2 except where noted)

**O4, the interrogations** (R30-1 items 1 and 2), on a numeric binding:
- `where is x` is the value (an int prints per N6);
- `why is x` is the last Δv of the table above;
- `how is x` is:

| last step | `why` | `how` |
|---|---|---|
| none yet (one observed value) | `null` | `null` |
| finite → finite, r = Δv / max(\|v\|, \|v_prev\|, scale) finite | Δv | `dh_zero / (dh_zero + \|r\|)` |
| finite → finite whose subtraction overflows | ±inf | `0.0` |
| finite → ±inf, or ±inf → finite | ±inf | `0.0` |
| inf → inf, same sign | `nan` | `nan` |
| inf → inf, opposite sign | ±inf | `0.0` |
| from or to NaN | `nan` | `nan` |

`how`'s fixed points: rest gives `1.0`; `|r| = dh_zero` gives `0.5`;
`|r| = dh_small` gives `0.09090909090909091`; `|r| = 0.005` gives
`0.16666666666666666`; `|r| = 0.05` gives `0.0196078431372549`; `|r| = 2`
gives `0.0004997501249375313`. The `at L`/`when N` forms read the same triple
from the history snapshot, which `trace_record_obs` fills.

**Where D2's state lives** (RULING R30-4 item 5):
- **Home.** `best` and `since` live on the binding's `ObserverSlot`, beside
  the rings. `observer_slot_record_num` writes them on every numeric record,
  elided samples included.
- **Readers that carry them:**
  - `trajectory of x` and its parser `observer_slot_from_trajectory`;
  - the `at L`/`when N` history snapshots: `ObsSnapshot` copies them, so a
    past `improving` reads the state of that moment;
  - ouroboros `aot_rt.h`, which mirrors the slot at its observe and
    trajectory sites (1766, 1866, 1905–1932).
- **The tape carries no observer state.** Replay recomputes every slot from
  the recorded values, so `best`/`since` are derived, and the tape and the
  window are unchanged, as the amendment requires. `tape_traj_feed` folds
  them like the rings.
- **`observer_slot_v_ensure`** resizes only the rings; the two scalars are not
  window-sized.

**Readers of the numeric entropy fields** answer from the value channel:
- `observe of x`: `[band, where, why, previous why]`;
- `trajectory of x`: `rel`, `raw`, `exact`, `best`, `since` and an exact
  `last_value`; `dh` is empty and `entropy`/`dH`/`last_entropy` are null;
- `classify of t` rebuilds those fields;
- `classify of [t, "entropy"]` on a numeric snapshot raises `value`;
- the loop stall backstop counts an iteration when the numeric subject's
  last relative step is quiet (`|r| < dh_zero`), OR any of its newest W+1
  retained input values (or the available prefix, the same window the
  amplitude clause reads) is non-finite, OR its window reads `diverging`,
  OR it reads `oscillating` with a non-contracting amplitude. The oscillation
  clause never counts a contracting amplitude; merely not converged never
  counts. The counter
  resets on every non-counting iteration. A retained non-finite input
  counts before any finite-amplitude test (RULING R31-7 amends
  R31-4's non-finite clause; count band amended by R31-5).
  Every certifying numeric predicate (`converged`, `stable`, `improving`)
  requires a finite window, so an iteration whose retained window holds a
  non-finite input is one on which the subject cannot certify. This clause
  reads input values only: an overflowing difference between two finite
  inputs does not count through it, so a finite contracting alternation
  keeps its convergence route.
  **Amplitude is a window fact:** split the newest W+1 retained input values
  (or the available prefix) into a recent half of floor(n/2) values and an
  older half of the remainder. For finite inputs let R and O be their
  maximum absolute magnitudes. Non-contracting means R >= O. A geometric
  decay of magnitudes has R < O; a constant alternation has R = O; a growing
  alternation has R > O. This uses only the retained window, without a
  forecast, tolerance or change to any numeric predicate. Integer and mixed
  magnitude comparisons preserve int64 ordering. A non-finite window does
  not establish this finite fact; the independent retained-input
  non-finite clause still counts unconditionally;
- the SIGUSR1 dump prints the value and the last Δv.

**Every writer of the numeric rings, and the token that deletes its old
form:**

| writer | where | callers | token |
|---|---|---|---|
| `observer_slot_v_push(s, double, double)` | eigenscript.c:912 | `observer_slot_record_value` | deleted; the rings are renamed `v_rel`/`v_raw` (from `v_window`/`vr_window`), so every direct ring access fails to compile |
| **`observer_slot_v_ensure(s, n)`** (rebuilds both rings on a resize; the critic's F14) | eigenscript.c:893 | `observer_slot_v_push`, `jit_sample_num_gated`'s capacity check | the ring rename forces it; it must also copy the exact-flag ring |
| `observer_slot_record_value(ObserverSlot *, double)` | eigenscript.c:1010 | eigenscript.c:1072, 1088, 1100, 1133; `tape_read.c:635` | deleted; `observer_slot_record_num(ObserverSlot *, EigsSlot)` |
| `jit_sample_num_gated(Env *, int, double)` (the JIT's inline elided writes) | vm.c:1793–1817 | `jit_helper_observe_assign_local` (vm.c:1840) | takes the `EigsSlot`; its inline writes fail on the rename and call `observer_slot_record_num` |
| `observer_slot_sample_num_gated(Env *, int, double)` | eigenscript.c:1265 | vm.c:1797, 1803, 1902, 5612, 5856; eigenscript.c:1277 | deleted with its double parameter |
| `observer_slot_sample_num(Env *, int, double)` | eigenscript.c:1290 | public | deleted |
| `observer_slot_update_num(Env *, int, double)` | eigenscript.c:1222 | vm.c:1845, 1907, 5597, 5859; ouroboros `aot_rt.h:1766` | deleted |
| `obs_slot_num(EigsSlot, double *)` (the int → double conversion) | vm.c:1780 | every observe site | deleted |
| the numeric arms of `observer_slot_update(..., Value *)` / `_sample_gated` | eigenscript.c:1072, 1133, 1277 | boxed numbers | call `observer_slot_record_num` |
| `observer_slot_from_trajectory` | eigenscript.c:1950–1965 | `builtin_classify` | the rename, plus reading `exact` |

Other tokens:
- **Entropy fields:** `entropy`/`dH`/`prev_dH`/`last_entropy` become
  `ent_*` (entropy channel only).
- **Settledness:** `observer_settledness(double dH)` is split into `_step`
  (the table above) and `_dh`.
- **History snapshots:** `trace_record_obs` takes an `ObsSnapshot`.
- **Callers of `entropy_of_num`:** its three numeric-binding callers are
  deleted (eigenscript.c:1225, the number arm at eigenscript.c:1858, and
  vm.c:260/262). The callers left are a number inside a container's entropy.

The JIT's observe helpers live in `vm.c` (1793, 1823, 1879, 2389). The other
sites are as in §7 and design round 2:
- `CASE(INTERROGATE_NAMED)` kinds 3–5;
- the `observe` list ops;
- `obs_stall_trajectory`;
- `obs_dump_scope`;
- `trace_query_at`/`_when`;
- `tape_traj_feed`, which feeds an int token as an exact int;
- `builtin_classify`;
- ouroboros `aot_rt.h` 1731, 1766, 1774, 1866, 1969.

**Token-less changes and their gates.** The predicate bodies (STD_p, the
alignments, the int mechanism) change without a token. Their gate is the
oracle (every capability verdict, every floor verdict) plus the MAP rows,
each tied to a plant. A verdict the tag got WRONG is not a floor verdict, so
the oracle cannot see a regression to it; each such mechanism has its own row
(#2325).

#### R3.2. O3, the `O cfg` record (unchanged from design round 2)

- **The record.** `h_low` leaves it: `O <stream> cfg <dh_zero> <dh_small>
  <window> <scale>`. The format stays 10 (mutable on the branch, never
  released; no writer has emitted `O cfg` since #1687).
- **The reader refuses any `cfg` record whose field count is not exactly 4**
  (§186). It exits 3 with
  `tape observer-configuration record has N fields, expected 4: <record>`,
  checked before any field is installed. Every branch build stamps
  `V 10 0.48.0`, so the field count, not the version, is what protects the
  reader.
- **The h_low fields go.** `ObsCfgRec`, `TapeObsCfg` and
  `TraceRecordingBinding` lose `h_low`, and `g_obs_h_low` is deleted (the
  token).
- **Files that change with it:** `trace.c`'s writer and grammar comment,
  `docs/TRACE.md`, `tests/test_trace_mt.sh:53` and `tests/test_replay.sh:669`.
- **Row:** `O3.ocfg-no-hlow`.

#### R3.3 and R3.4

**R3.3: #1580's scale experiment. Done; no rule adopted.**

Design round 5 gave R3.3 two jobs: choose #1580's scale rule by the
experiment registered on #1580 (2026-10-26), and build the float twin of
#1830. RULING R33-1 (#1580, 2026-11-11, posted before any data) restated the
experiment on the branch as R3.1 and R3.2 had left it, and withdrew the float
twin. This is the record of what ran. The tables are in the posts on #1580.

- **The subject and the instrument.**
  - F0 is the branch at `54008422` with its floor as it is: every scale read
    goes through `obs_floor_scale(slot)`, which returns the state's scale,
    0.001.
  - The instrument is a Python port of that classifier. It was proven
    against that commit's recipe-built binary before any arm ran: 263,554
    compared values in each of two runs, no mismatch.
  - Its populations and fixtures were sealed by a manifest before the first
    measurement. The fifth and last has sha256
    `4620e6d21065ec7d2d87388967ddb1d5d12b567aa043d1b300162979a1bbd32a`.
- **The arms.** F0; STD-rel (no floor); a floor of `f` times the largest
  value in the window, and of `f` times the largest value the binding has
  shown, for `f` in {1e-2, 1e-3, 1e-4, 1e-6}; and the additive form
  `1 + |x|`, the control that must show unit dependence. Exact integer
  windows keep their own absolute rule in every arm.
- **What came out** (61 base rows at three scales: 194 comparisons, 50 of
  them above the floor; 18 readings of rows whose limit is zero).
  - The control was met: the additive form flips 10 of the 50.
  - F0 flips none of the 50, and 7 of the 194, all of them below the floor.
  - The four history-peak arms flip none of the 194 and read all 18
    zero-limit readings `converged`. They lose more than the registered
    0.01 of balanced accuracy against F0 on `converged`, `stable` and
    `improving`. The whole loss is two checkpoints of rows near 1e-12, and
    one lost positive checkpoint of `converged` is 1/72, which is more than
    that margin.
  - The four window-peak arms and STD-rel read none of the 18 `converged`.
    The ruling had shown before any data that they could not.
  - So no arm with a floor that follows a peak was feasible. STD-rel was
    then tested alone on the fixed confirmation population, and failed it
    (none of the six zero-limit readings there `converged`). By the
    registered rule the floor stays as it is and #1580's Done-when is
    reopened.
  - With no feasible arm there was no choice to build (R33-1, item 18) and
    no fraction for the local leave-one-out (item 19).
- **Replication.** A blind rerun of the port's part of all three steps on
  another machine gave the same bytes for 35 of 35 output files.
- **What R3.3 changes in the runtime: nothing.** No line of `src/` moved in
  R3.3, and `obs_floor_scale` is as R3.1 wrote it. The files that hold the
  observer (`src/eigenscript.c`, `src/eigenscript.h`, `src/step.c`,
  `src/vm.c`, `src/tape_read.h`) are at this commit byte for byte those of
  `54008422`, the commit the port was proven against.
- **Where the instrument is.** It is not in this tree. It stays on the
  commit it was sealed on, published as two tags:
  - `phase2-r33-choice`: the instrument at the fifth manifest, with the
    calibration choice committed on top of it;
  - `phase2-r33-replication`: the same instrument with the inputs and the
    posted outputs that the replication compared.

  R33-1's section 8 said "as new files on the branch". This is the one
  departure from it, and it moves no measurement and no rule. The reasons:
  the instrument is 725 files and 18.7 MB (its code, its sealed fixtures and
  readings, and the three files of the choice) beside a tree of 3,618 files
  and 18.1 MB, and a sealed file should not come under the gates of a tree
  it was not sealed on.
- **The float twin was withdrawn** (R33-1, section 6). The rule "a same-sign
  run of ulp-sized float steps is motion" was made testable as ten same-sign
  float steps of one to four ulps. Two of the ruling's reasons stand:
  - it called a converging sequence diverging (`1 + 1e-13 * 0.99^n`, at 144
    checkpoints): inside ten steps, a counter at the resolution of a double
    and a sequence still converging there are the same data, so the rule
    trades one wrong reading for another;
  - it is not one of the registered mechanisms.

  The ruling's third reason was wrong, and is corrected here and on #1580.
  Item 23 said the rule did not reach the float counters of H1's family 14.
  The frozen `families.py` gives that family four float counters: from 1e6
  and 2^40 by 1, which the rule does not reach, and from 2^50 by 1 (four
  ulps) and from 2^53 by 2 (one ulp), which it does. So at the reveal the
  subject reads those two as `converged` and not `diverging`, where the
  withdrawn rule would have read them right. The withdrawal stands on the
  first two reasons. A rule for float counters is work for after the reveal,
  and the pre-registration judges a change made after the reveal on a fresh
  sealed set.

  What stays true is in `docs/PREDICATES.md` under the documented residuals:
  a float counter reads `stable` and then `converged` once it is large, with
  the measured magnitudes. #2326's rows record it; they enter the corpus
  after the reveal, because the frozen judge pins that file. The row
  `O2.float-counter-2p53-by2` that design round 5 planned is not added.
- **`issue1891_underflow_tail` is not fixed here.** Design round 5 promised
  that R3.3 would fix its `converged`. Every arm of the experiment reads
  that row as F0 does, so no floor rule changes it. It is a documented
  residual.

**R3.4: #1419's `chaotic`** (the owner's 2026-10-01 decision, Option 1).
- **Not built in Phase 2.** It adds one predicate and changes nothing the
  observer says today, so the landing does not wait for it. #1419 keeps its
  Done-when, and the design below stands for when it is built.
- **What it is.** A separate predicate that requires `oscillating`; `chaotic`
  is a reserved word.
- **What does not change.** `report` strings and priority (STOP-8 is
  withdrawn).
- **How it is graded.** By the sign of the external Lyapunov exponent
  (chaotic = positive, above the 0.05 band), on #1419's 101-point sweep,
  window 16, with 3.56 pinned.
- **STOP-7, ruled.** The recurrence detector keeps its own internal 17-value
  history. No setter is revived, and nothing is downgraded to "ungraded".
- **The oracle PR comes first**, as #1757 did.

#### Candidate arm R3 (deviations from STD, not scheduled)

These ideas are recorded so that a later arm can be built and judged against
R3-STD on H1, under the amendment's step 3 (+0.05 BA, lower CI bound above 0).
Nothing in Phase 2's landing depends on them.

**Conservative `converged` (#2724).** The 2026-10-26 pre-registration
proposed judging this mechanism on H1 against R3-STD (RULING R30-3
item 3). The reveal retained v0.47.0's `converged`. The follow-up
experiment in #2724 therefore uses that shipped predicate as its baseline
and requires a fresh sealed set. The harmonic row's disagreement
(`harmonic@2000 converged`) remains a documented limit. The travel bound
below was design round 2's attempt at this mechanism.

| idea (design round 2) | what it does | the critic's refuting probe |
|---|---|---|
| remaining-travel bound, `R = \|d0\|·ρ/(1−ρ)` | vetoes a monotone window whose geometric tail exceeds the tolerance (#1752's conservative `converged`) | round 2 F1: `travel_bound` returns R = 0 when a sign reversal ends the run, so a warm-up loss (`1.0, 1.2, 1.4, 1.6`, then `0.2 + 1.4/√(i−2)`) reads `converged` at i = 12, 2213 × eps (R3-STD and today: never). F2: on noisy harmonic, the base path bypasses the bound (1425 of 3000 prefixes). F8: sublinear tails are under-estimated by (p+1)/p |
| the W−1 monotone acceptance path | certifies a full window of 9 strictly contracting same-sign steps without the base window test | round 2 F1 (any reversal plus 9 shrinking steps); F3: a decelerating run followed by one tiny step (a ramp with steps ×0.99 and then a 1e-6 step reads converged at 30) |
| `rho = max(geometric mean, newest ratio)` | its plant is caught by the wrong row | round 2 F4 |
| `top` (no new record high within W) as `improving`'s boundedness | replaces `_expanding` | round 2 F9: bounded losses with record-high spikes lose 10.7% of Keras-true checkpoints; on unbounded noise it is true on 6,941 checkpoints the definition calls false |
| `equilibrium` without the `raw_oscillating` exclusion | +2 corpus verdicts | round 2 F5: periodic fluctuation, walks and trends read stationary (period-4: 100% against 50% today and 0% for reference.py); NIST 6.4.4.2 excludes periodic fluctuation |
| `report` ranks `improving` above `oscillating` | R30-1 item 5 | its condition (item 2 of the round-2 brief) is not met by STD_improving on bounded losses with record-high spikes; the ranking is unchanged in R3.1 |

These probes are not MAP rows. They are in `out/r3/model/critic_r2/` and in
the design-round-2 rows moved to the R3.0 report (`O2.noise-equilibrium`;
`O2.noisy-loss-improving-count`'s round-2 value of 96).

#### Residuals of R3-STD (stated for `docs/PREDICATES.md`)

RULINGs R31-6 and R31-7 record three stall-backstop residuals without
changing the registered numeric predicates or report ranking:

- **Longer constant-amplitude cycles need not stall.** The half-window
  maximum comparison sees a recurrent peak in both halves only when the
  peaks fit each half. At the default W = 10 the recent half has
  floor((W+1)/2) = 5 inputs; a period of 6 or more can miss its peak there
  and reset the counter. The period-6 cycle `[5, 1, -2, 3, -2, 1]` hangs on
  R3-STD, `c8e59616` and main. This is a Phase 3 candidate alongside the
  certified-verdict work, not a Round 3 predicate change.
- **Sparse non-finite inputs need not stall.** A non-finite value recurring
  less often than once per W+1 retained inputs leaves a finite window each
  period and can reset the counter. At default W = 10, R31-7 records a
  period-12 cycle with one NaN hanging on the current path and `c8e59616`.
  This is a Phase 3 candidate alongside the certified-verdict work.
- **Slow contracting alternations can take many iterations.** From 1.0,
  multiplier -0.999 exits `normal`/`converged` at 14511 iterations and
  -0.9999 at 145089. Cost grows approximately as ln(scale)/ln|r| as the
  multiplier r approaches -1. A still-contracting amplitude does not count
  through the oscillation arm; these are ruled convergence-route costs.

Under STD_converged, the model gives (every prefix,
`out/r3/model/std_probes.py`):
- **Sublinear tails certify early.** STD_converged is the windowed Cauchy
  test: it certifies when 10 consecutive steps span at most τ, whatever the
  tail still owes. On a p-series with p = 2 it first reads `converged` at
  n = 82, when the error is 7.3 × eps. With p = 1.5 that is n = 257 at
  47.6 × eps, and for `1 + n^−0.5` it is n = 286 at 59 × eps.
  - Today's runtime does the same and earlier: n = 33 at 17.6 × eps,
    n = 65 at 93.9 × eps, and n = 67 at 121 × eps.
  - The (p+1)/p factor the critic measured belonged to the candidate arm's
    travel bound, not to STD.
  - PREDICATES.md's honesty bound already states the class: "a slowly
    converging sequence reads `converged` while still ~1e-2 from its limit".
    R3.1 restates it with these figures.
- **Slow divergence.** The harmonic series reads `converged` from n = 1295
  (706 of 2001 prefixes; today from n = 183), and it is never `diverging`.
  This is STD_converged's documented limit: the windowed Cauchy test cannot
  see slow divergence, the honesty bound PREDICATES.md states. RULING
  R30-3 item 3 identified conservative `converged` as a candidate
  mechanism for this case. #2724 tracks the experiment against the
  shipped predicate.
- **Noise.** Harmonic plus U(±1e-3) reads `converged` on 1675 of 3000
  prefixes, first at k = 1094 (today: 1750, first at 207). A diameter test
  cannot tell bounded noise around a drift from rest.
- **`stable`'s slow-divergence residual** (RULING R30-4 item 10), beside
  `converged`'s. Under D1 the 1% band reads the same family settled, where
  the label says not:
  - the scored verdicts: `harmonic@300`, `@2000`, `log_n@300`, `sqrt_n@300`,
    `inv_log@300`, `ml_loss_power@2000` and `sin_iter@2000` read
    `stable = true` with the label false;
  - harmonic first reads `stable` at n = 101 (1900 of 2001 prefixes).

  A diameter band cannot see a drift slower than its band, so this is the
  same honesty bound.
- **Incumbent `diverging` misses.** The incumbent `diverging`, unchanged in
  R3.1, never reads slow divergence: `harmonic@60`/`300`/`2000`,
  `log_n@300`, `sqrt_n@300`, `hardy_xxiv5`, `sawtooth_up`.
- **One-step pause.** A counter or ramp that pauses for one tiny step never
  reads `converged`: the window's diameter still spans the earlier steps
  (0 prefixes on all four pause probes).
- **The exact-int mechanism's boundary: a window with one inexact step**
  (RULING R30-4 item 10).
  - The mechanism is decided per WINDOW: the absolute tolerance and the zero
    noise floor apply only when every step in the window is exact.
  - A window that holds one float value, or one int step that does not fit
    int64, takes the float path with the relative tolerance.
  - Model probe: `int64_count` with x₂₅ written as a float reads `converged`
    and `stable` at prefixes 25 to 35 (11 prefixes), until the window is
    all-exact again at 36.
  - #1754's verdict there is `converged = false` (the sequence is unbounded),
    so those 11 readings are wrong: #1830's class, for the length of one
    window.
  - It is stated as the boundary, not fixed in R3.1: a mixed int/float window
    has no exact difference to judge. The float twin, which was to give float
    steps of that size a rule, was withdrawn in R3.3 (RULING R33-1, section
    6), so the boundary stays a documented residual.
- **The warm-up and dip probes** of round-2 F1 also never read `converged`,
  and neither do #1990's two `x ← x + 1/x` runs.

#### Cost

The observe ops run behind the #915 gate. Of the cost corpus, the gate is
open on three rows (observe calls):
- `bench/conservative_observed_loop`: 115,001;
- `bench/conservative_unobserved_loop`: 60,001;
- `tests/bench_perf.eigs`: 172,015.

`bench/unobserved_armed_loop` makes 1,200,003 elided samples. Every other row
makes 0.

**Predicted direction:**
- **Down on the three open-gate rows.** Each numeric observe drops
  `entropy_of_num`'s two `log2` calls and the dH bookkeeping. It gains one
  overflow-checked subtraction and one byte store.
- **A small rise on `unobserved_armed_loop`.**
- **Unchanged elsewhere.** STD_p runs per query, O(W).

A decrease is reported, not declared. A rise above +0.3% is declared and recovered before the next release is cut
(the decision of 2026-11-19 keeps the rows through the landing). The measurement is
hosted (CodSpeed).

#### Gates and plants (R3.1, R3.2)

**Gates:**
- **`gate.O1.oracle-floor`:** `make observer-oracle EXPECT=ieee,int64`,
  with decision rule 6 as written (RULING R30-4 item 1): no line attributed
  to #1830, or tagged `R3`, remains in `tests/phase2/oracle_expect.txt`.
  The file is empty. D6 already removed the four `ieee_nan_recover@13 stable`
  lines when its W + 1-value label changed to false.
- **`gate.O2.predicate-floors`:** the same run's line
  `floor: 1872 verdicts checked, 0 lost`.
- **`phase2_check.sh --through R3.1`** (R3.1 adds the landed `R3.1` and
  `R3.2` rows to `ROUNDS` and retags the `[R3]` rows), then
  **`--through R3.2`**. Later rounds join `ROUNDS` when their first row or
  gate lands.
- **The registered decision rule on H1**, at the reveal.

**Plants.** Each runs once, at acceptance, with `tools/phase2_plants.sh`'s
procedure. The named check must go red on its own message.

| plant | named check that must go red |
|---|---|
| the int mechanism's absolute tolerance removed (an all-exact window uses τ(x)) | oracle `CAPABILITY WRONG ... int64_count@10 converged`; row `O2.int-counter-2p53` |
| the int mechanism's zero noise floor removed | oracle `... int64_count@10 diverging`; row `O2.int-down-counter-2p53` |
| the exact flag set for boxed ints only (\|v\| or \|v_prev\| ≥ 2^47; SMI pairs never exact) | row `O2.int-smi-alternating` (`[1000000, true, true, true, false]` under the plant, against `[1000000, false, false, true, false]`). Every other row stays green under this plant: the int rows, the JIT row and the oracle all use boxed ints at 2^53, and the model scores 636/702 with 0 keys lost under it, so this row is the plant's only check |
| `jit_sample_num_gated` keeps its inline double ring writes (no exact flag) | row `O1.unobserved-jit-sample` (`fn-stop` tier: the int-move form reads `[true, true, false]`) |
| a NaN current value keeps R2.2's `diverging` veto | oracle `... ieee_nan@3 diverging`; row `O2.nan-all-false` |
| the inf sign rule removed | oracle `... ieee_inf_alternating@20 oscillating`; row `O2.inf-alternating-oscillates` |
| STD_converged replaced by the incumbent band | row `O2.harmonic-not-converged` (converged `true` at 300) |
| STD_improving replaced by the incumbent contraction band | rows `O2.report-noisy-loss`, `O2.noisy-loss-improving-count` (51 becomes 0) |
| `report` at NaN returns `moving` | row `O2.nan-report-undefined` |
| `where is x` reads entropy | row `O1.where-is-value` |
| `how` on an infinite step uses the formula alone | row `O4.how-infinite-step` |
| the `cfg` reader ignores fields after the fourth | row `O3.ocfg-no-hlow` |

RULING R31-4 adds five separately counted stall-clause/order plants to that
once-at-acceptance run. R31-7 replaces R31-6's sixth plant with three
retained-window/finite-overflow plants. R31-8 adds the prefix index plant
and R31-9 adds its opposite direction, for ten stall plants in total:

| stall-clause/order plant | named check that must go red |
|---|---|
| quiet last relative step | `stall-contract: FAIL quiet-jitter tier=...` |
| the whole retained-input non-finite clause | `stall-contract: FAIL nan tier=...` |
| diverging window | `stall-contract: FAIL doubling tier=...` |
| oscillating with a non-contracting amplitude | `stall-contract: FAIL alternating tier=...` |
| oscillating early return moved before the non-finite clause | `stall-contract: FAIL infinite-alternating tier=...` |
| non-finite clause narrowed to the current input only | `stall-contract: FAIL nan-period3 tier=...` |
| non-finite window shortened by one input | `stall-contract: FAIL nan-window-edge tier=...` |
| R31-6's non-finite-step half restored | `stall-contract: FAIL overflow-contracting tier=...` |
| non-finite reader starts at `values_head - i`, one slot ahead | `stall-contract: FAIL nan-prefix-jitter tier=...` |
| non-finite reader starts at `values_head - 2 - i`, one slot back | `stall-contract: FAIL nan-newest-jitter tier=...` |

**Witness deviation (R31-8).** The three R31-7 witnesses did not distinguish
a one-slot index error. The ring holds exactly W+1 inputs, so a full scan
reads the same set from any starting slot once the ring fills. The periodic
witnesses start with a finite oldest prefix input, and the overflow witness
has only finite inputs. `nan-prefix-jitter` instead places the NaN in the oldest
available prefix slot: the correct reader counts its first iteration, while
the wrong index drops it and stalls at 101. No W+2 row is added: the read
length is capped by the W+1 ring, making that change equivalent at the
default window. Runtime rules, arms, split and decision rule are unchanged.

**Witness deviation (R31-9).** R31-8 covered dropping the oldest prefix
input, but the opposite index error drops the newest. It moves
`nan-alternating` from 100 to 101 and `nan-period3` from 101 to 102, both
inside their unchanged `100..112` bands. `nan-newest-jitter` places one NaN in the
newest prefix slot at iteration 5: the correct reader stalls at 101, while
the reader starting at `values_head - 2 - i` stalls at 105. The two exact
rows carry the starting index; the R31-5 periodic bands remain unchanged.

**Reader degrees of freedom (R31-9).** This is the bounded witness list for
the reader; the critic's prior (e)/(f) results are not extra registered plants.

| degree of freedom | witness row(s) | plant that distinguishes it |
|---|---|---|
| start slot one too far forward, dropping the oldest prefix input | `nan-prefix-jitter` | `r318-stall-window-index` |
| start slot one too far back, dropping the newest prefix input | `nan-newest-jitter` | `r319-stall-window-newest` |
| extent one short | `nan-window-edge` | `r317-stall-window-extent`; one long is equivalent because the ring holds W+1 |
| wrap modulus and source of the count | `nan-window-edge` and `nan-prefix-jitter` | critic (e), wrapping by `v_cap` instead of `values_cap`, is killed by `nan-window-edge`; critic (f), using `v_window_count` instead of `values_count`, is killed by both rows |

**Witness deviation (#2407).** The restored `converged` ends a loop whose
subject settles without oscillating before the stall counter can reach 100,
so the witnesses that settled (`quiet`, `nan-prefix`, `nan-newest`, and
`additive` with its one zero step) now certify at 10, 11, 16 and 9 and no
longer reach the rule. Nine cases carry what they pinned:

| case(s) | what moves | what it pins |
|---|---|---|
| `quiet-jitter`, `nan-prefix-jitter`, `nan-newest-jitter` | a fixed ±1 pattern, which the restored test reads as raw-oscillating and never certifies | the quiet threshold (steps of 994 around 1e6: the largest relative step is 994/994036, as the replaced case's first step was 1/1001) and the two index witnesses with their exact counts, 100 and 101 |
| `quiet-jitter-small`, `nan-prefix-jitter-small`, `nan-newest-jitter-small` | the same patterns under the state floor (values around 5e-4, where the floor is 1e-3) | the relative step's denominator when it is the floor and not the value: a quiet clause that asked for a magnitude would pass every case at 1e6 |
| `additive-single` | a runaway of 0.02% a step from its first assignment; `stable` is false throughout | the quiet clause counts a window that does not jitter: exactly 100 |
| `additive-run-in` | the same runaway after eleven shrinking steps of 0.94% down to 0.14%; for nine iterations `stable` is true and the last step is quiet | the quiet clause does not ask `stable`: exactly 100, where a clause that also required `!stable` stalls at 109 |
| `monotone-decay` | steps that shrink from 0.89% and stay above the quiet threshold through iteration 135, `stable` true from the first full window | the quiet clause reads the step and not the predicate: it certifies at 145, where a clause that fell back on `stable` stalls at 109 |

The set was sized by measurement, not by argument. 1,045 edits of the stall
reader, of the loop's counter and of the 24 functions the reader calls (994
single edits made by rule, and 51 written by hand, a few of which move a
whole arm) were each built on both sides of #2407 and run against that side's
contract (#2427 has the population's rules, the table and the runs). 971
build to a changed binary. The contract before #2407 sees 407 of them; this
one sees 399 of those 407, and 43 that the earlier one does not. Of the other
eight, seven change when the loop's own condition ends the loop and not what
the stall reader decides (at every call that the clean and the edited build
both make, it decides the same), and that condition is the `converged` test
#2407 replaces. The eighth deletes the only assignment of a variable that is
then read: the compiler reports it, and two compilers build it to different
behaviour. What the population does not hold (an edit of two places, a gate
of two comparisons, an integer subject, the entropy route of the quiet test)
is on #2434.

R31-5 pins the three alternation exits to `stalled` in 100..112, allowing
the incumbent oscillator to fill before counting. The damped control stays
`1454 normal converged`.
The ordering plant moves the actual early return, not commutative OR terms;
its finite-only amplitude test must not suppress a current infinity.

The NaN isolates the non-finite term: infinity also reads `diverging`, so
removing the whole non-finite term cannot distinguish an inf witness.
The period-3 cycle `[1.0, 2.0, nan]` isolates retained non-current inputs;
the period-W+1 cycle `[512, 256, 128, 64, 32, 16, 8, 4, 2, 1, nan]`
isolates the oldest retained input. Both must stall in 100..112 in all
four tiers. A contracting finite alternation whose raw steps overflow for
at least 100 iterations must instead retain its exact measured
`normal`/certified count. A runaway reaching infinity remains an unplanted control
and must stall.
The full harmonic tail from n = 1 is measured without an exit requirement;
the quiet-clause fixture instead pins the stated 100 quiet-iteration rule.

**Hosted list:**
- the observer oracle lane;
- the suite, release and ASan;
- TSan (the #607/#1867 fold seam must still go red);
- CodSpeed;
- `tools/replay_diff.sh`;
- the doc fences (suite [89]/[90]);
- `phase2_check` in four tiers;
- `phase2_plants.sh`;
- the H1 reveal.

#### Docs

These land in R3.1, except TRACE.md, which lands in R3.2.
- **`docs/PREDICATES.md`:**
  - the numeric definitions become STD_p for the three predicates and the
    incumbent for the other three, each cited;
  - the residuals above;
  - the non-finite rule and `"undefined"`;
  - the int mechanism;
  - the entropy route reduced to non-numeric bindings.
- **`docs/OBSERVER.md`:** `where`/`why`/`how` and the case table.
- **`docs/SPEC.md` and `docs/BUILTINS.md`:** `observe`, `trajectory` and
  `classify`.
- **`docs/TRACE.md`:** `O cfg`.
- **The front doors:** `README.md`, `docs/llms.txt`, `docs/SYNTAX.md`,
  `docs/COMPARISON.md`, `docs/STDLIB.md`, `docs/ARCHITECTURE.md`,
  `docs/DEBUGGING.md` and `docs/DIAGNOSTICS.md`.
- **`changes/`:** fragments.
- **Executable fences:** the 22 fences that read the observer, listed in the
  R3.0 report.

#### The existing-test inventory

`inventory_r2.tsv` lists 238 files (classes A–F, design round 2).
`inventory_r3.tsv` adds the sub-round that moves each file:

| class | what the file uses | sub-round |
|---|---|---|
| A | `where`/`why`/`how` | R3.1 |
| B | `h_low` / `get_observer_thresholds` | R3.2, plus R3.1 for the threshold builtin's docs |
| C | `improving` | R3.1 (STD_improving) |
| D | `observe`/`trajectory`/`classify`/entropy | R3.1 |
| E | `O cfg` | R3.2 |
| F | the other predicates | R3.1 for `converged`/`stable`, unchanged for the incumbent three, which no sub-round moves (R3.3 adopted no rule) |

R3.1 runs every R3.1 file on the base and on its build before hosted CI.
`make test-changed` is not the instrument for this.

### Round 5 obligations (recorded by earlier rounds)

Round 5 gives the JIT and the leaf evaluator their int fast paths (§4.4).
It must also recover the declared interpreter costs in
`tests/phase2/cost_expect.txt`: an `off` row runs with `EIGS_JIT_OFF=1`, so
native execution alone cannot recover it. R1.5's fresh R1.4 controls attribute
the DMG-shaped benchmark's N8 increment to exact-int state reaching generic
dictionary/boxed Value paths. The other moved rows have no bitwise operations;
their measured increment is shared VM/helper code generation, including an
out-of-line `slot_from_int`. Interpreter int/slot paths are therefore part of
R5's recovery obligation; each row retains its measured bound and component.

#### R5 measurement of integer paths (#1758)

[Hosted run 49045023247](https://github.com/InauguralSystems/EigenScript/actions/runs/49045023247)
built the source at `1d295262` (measurement branch `fd060e3c`) in the
pinned dev image. The [branch comparison](https://github.com/InauguralSystems/EigenScript/actions/runs/49045023247/job/150860261717)
ran `tools/phase2_cost.sh` against `99ea5ca6`, which has the same runtime
and build files as `8ed0b824`. It checked output equivalence too. The
[declaration check](https://github.com/InauguralSystems/EigenScript/actions/runs/49045023247/job/150860261714)
measured against the pre-number-model reference `1c2890b3`. Each
difference below uses two instruction counts from the same job.

The [first comparison](https://github.com/InauguralSystems/EigenScript/actions/runs/49043967632)
recovered 29 rows. Three remained above +0.3%. Passing small built-in
integer results back to the JIT as immediate slots and handling integer
true division there kept the resampling loop in native code. Reusing
numeric dictionary cache hits for both local and stack receivers
recovered the DMG workloads. The declaration check flagged the remaining
three ceilings as stale. All 32 rows now use fewer instructions than both
references, so none needs a temporary declaration. The hosted gate checks
each against both baselines. `bash tools/phase2_cost.sh --final` checks
that the cost and observer ledgers are empty.

| Workload | Tier | Change vs branch base | Reference Ir | Candidate Ir | Change vs reference | Declaration |
|---|---|---:|---:|---:|---:|---|
| `bench/alloc_heavy.eigs` | jit | -21.4001% | 1156194011 | 1103619776 | -4.5472% | recovered |
| `bench/alloc_heavy.eigs` | off | -12.8715% | 1366724201 | 1229757489 | -10.0215% | recovered |
| `bench/conservative_observed_loop.eigs` | jit | -21.0916% | 78137397 | 53785255 | -31.1658% | recovered |
| `bench/conservative_observed_loop.eigs` | off | -16.6256% | 93968920 | 70716494 | -24.7448% | recovered |
| `bench/conservative_unobserved_loop.eigs` | jit | -21.8413% | 63585627 | 52215124 | -17.8822% | recovered |
| `bench/conservative_unobserved_loop.eigs` | off | -16.7904% | 79637107 | 69586364 | -12.6207% | recovered |
| `bench/dict_ops.eigs` | jit | -4.6672% | 100701863 | 95829356 | -4.8385% | recovered |
| `bench/dict_ops.eigs` | off | -2.3138% | 104665859 | 101679106 | -2.8536% | recovered |
| `bench/observed_loop.eigs` | jit | -13.4639% | 43976353 | 37573744 | -14.5592% | recovered |
| `bench/observed_loop.eigs` | off | -8.7539% | 62227840 | 56924915 | -8.5218% | recovered |
| `bench/observer_gate_soft_keyword.eigs` | jit | -13.4400% | 44138129 | 37650867 | -14.6976% | recovered |
| `bench/observer_gate_soft_keyword.eigs` | off | -8.7430% | 62389865 | 57002412 | -8.6351% | recovered |
| `bench/scalar_loop.eigs` | jit | -40.9451% | 32636198 | 28153405 | -13.7356% | recovered |
| `bench/scalar_loop.eigs` | off | -21.6184% | 46101990 | 41338747 | -10.3320% | recovered |
| `bench/string_build.eigs` | jit | -0.6073% | 65068407 | 64422401 | -0.9928% | recovered |
| `bench/string_build.eigs` | off | -3.1780% | 68437236 | 65382540 | -4.4635% | recovered |
| `bench/unobserved_armed_loop.eigs` | jit | -44.6641% | 561430370 | 546211255 | -2.7108% | recovered |
| `bench/unobserved_armed_loop.eigs` | off | -13.9447% | 872009102 | 862739409 | -1.0630% | recovered |
| `bench/unobserved_loop.eigs` | jit | -13.4606% | 43986015 | 37583901 | -14.5549% | recovered |
| `bench/unobserved_loop.eigs` | off | -8.7524% | 62237265 | 56935062 | -8.5193% | recovered |
| `tests/bench_buf_mix.eigs` | jit | -65.6208% | 391665774 | 345296292 | -11.8390% | recovered |
| `tests/bench_buf_mix.eigs` | off | -32.0925% | 822131973 | 689137771 | -16.1767% | recovered |
| `tests/bench_buf_resample.eigs` | jit | -58.8808% | 534767771 | 404723410 | -24.3179% | recovered |
| `tests/bench_buf_resample.eigs` | off | -16.9103% | 923228083 | 822303713 | -10.9317% | recovered |
| `tests/bench_dmg_shape.eigs` | jit | -61.6778% | 1343741535 | 1217532077 | -9.3924% | recovered |
| `tests/bench_dmg_shape.eigs` | off | -29.1608% | 2531404595 | 2237733137 | -11.6011% | recovered |
| `tests/bench_idxset.eigs` | jit | -64.8882% | 98442201 | 88093161 | -10.5128% | recovered |
| `tests/bench_idxset.eigs` | off | -38.6700% | 249834625 | 154426543 | -38.1885% | recovered |
| `tests/bench_pcm_codec.eigs` | jit | -63.7747% | 215955734 | 211791317 | -1.9284% | recovered |
| `tests/bench_pcm_codec.eigs` | off | -30.2964% | 521563678 | 411435903 | -21.1149% | recovered |
| `tests/bench_perf.eigs` | jit | -25.6230% | 263897478 | 226739860 | -14.0803% | recovered |
| `tests/bench_perf.eigs` | off | -13.4310% | 302000692 | 271652221 | -10.0491% | recovered |

The [integer](https://github.com/InauguralSystems/EigenScript/blob/fd060e3c/r5-int.eigs)
and [float](https://github.com/InauguralSystems/EigenScript/blob/fd060e3c/r5-float.eigs)
controls alternate list and buffer stores and reads with leaf fetches for
20,000 rounds. They use the same loop and differ in the subscript and
stored value literals. Cachegrind counted the following instructions.

| Control | Tier | Branch base Ir | Candidate Ir | Change |
|---|---|---:|---:|---:|
| Integer | jit | 147546350 | 82094189 | -44.36% |
| Integer | off | 159604950 | 94398578 | -40.85% |
| Float | jit | 79393797 | 75665154 | -4.70% |
| Float | off | 98320968 | 96839103 | -1.51% |

#### JIT fixture coverage

R5 runs the float fixtures below and their integer twins (#1858).
`tests/jit_fixture.sh` makes the twins by changing only integral decimal
literals to integers. Both versions keep the same function names, calls and
control flow. On builds with a JIT backend each row checks its own
`EIGS_JIT_HOT` table.
- `tests/tsan_spawn_emitted_jit.eigs` (TSan shape fixture, R1.3 CI fix).
  The final call of `spawner` reaches a native return while the otherwise
  identical `spawner_control` finishes at a byte offset. Each twin has a
  separate row in `SHAPE_FIXTURES`.
- Five more JIT-purposed fixtures (#1858, the R1.3 hardening round). Each
  compiled less, or nothing, once int literals were refused. The assertions
  use the named function so unrelated compiled chunks cannot satisfy them.
  - `tests/test_spawn_jit.eigs` (suite [100] and the TSan slice). The
    main-thread `check` must have a nonempty compiled prefix after workers join.
  - `tests/test_underarity_1661_repro.eigs` and
    `tests/test_underarity_1661_trycatch.eigs` (suite [0fd]). Both run in
    all three tiers. The forced-JIT run checks that the functions reading
    the trailing parameter compiled. In the first fixture the interpreted
    default prologue forwards the bound slots to `required`. In the second
    fixture the recursive function `g` reads both parameters directly.
  - `tests/tsan_mt_clear_respawn.eigs` (the TSan slice). The `hot` function
    must reach a native return and the module must compile a loop via OSR.
  - `tests/test_spawn_jit_warm.eigs` (suite [129] and the TSan slice).
    `helper` must reach a native return during warmup.

### Risks across both rounds

- The AOT is a round of its own (ouroboros, pinned to the integration SHA).
  Its numeric model is C `double` throughout: 294 `double` in aot_rt.h and
  228 in compile.eigs, with `make_num` 40+27 and `num_guard` 61+27. Under
  Alt 1R its generated C fails to compile against the renamed runtime,
  which is loud.
  - The AOT's existing int census (a `long` storage regime for counters)
    must follow literal kinds, not inference.
  - `fuzzdiff` must never apply `ULP_BOUND` to an int result (the
    aot-differential skill: "Integer data compare exactly even inside a
    reduction arm").
- Consumers. N6 printing moves goldens in all 16; N4 changes `%` on
  negatives; (A) raises where doubles lost precision silently; Q1 raises on
  a non-integral count, handle or byte, and on a byte outside 0..255 that
  used to wrap; Q7 raises on a duration or window size the C call cannot
  honour. The DMG emulator feeds `ppu_render_frame` its memory buffer
  through `buffer_read_byte`; the consumer acceptance run (Done-when) shows
  whether any program stored a non-byte there.
- Observer. Until round 3, ints are observed as their double value (the
  distance channel works on doubles), so `where`/`why`/`how` keep today's
  meaning.
- The leaf evaluator. It is off while recording, so every recorded run and
  every live run compute leaf helpers on different evaluators. The `trace`
  tier is the only thing that keeps them equal; it runs on every row.

---

## 9. Test plan

### 9.1 `tests/phase2/MAP.md`

The skeleton is committed with this design. Every item (N1-N14, N4b, (A),
(B), T1, O1-O4) has planned rows, each recording:
- an id;
- the program;
- the expected branch output;
- the round that lands it;
- why the row **fails on the v0.46.0 tag**;
- its **shape** and its **tier witness** (below).

Behaviour the branch must *preserve* (`1 == 1.0` is true on both binaries)
cannot fail on the tag, so it is pinned two ways:
- inside a mapped row that also checks the kind (the row fails on the tag
  because the kind is invisible there);
- as a separate **control** row, counted on its own line and never in
  `tag_fail` (§121: each population pinned separately).

**Shapes.** The round-0 rows were all module-level straight-line code. The
critic ran them: both JIT tiers printed `[jit] scanned=0 compiled=0`, so
`phase2_check.sh`'s three tiers would have run the interpreter three times,
and no row reached a JIT producer emitter or the leaf evaluator. Every row
now has one of four shapes:
- `S`: straight-line module code. It runs interpreted in every tier and
  claims nothing about tiers (witness `none`). These rows pin semantics.
- `L`: a one-line helper, `define h(x) as: return <expr>`, called K >= 1
  times: the leaf evaluator's shape (§4.5).
- `F`: a multi-statement function called at least 60 times, above the
  default entry threshold of 50 (jit.c:2478): the function JIT's shape.
  `EIGS_JIT_HOT` records a chunk's LAST run, so the witnessed call must be
  the function's last call (round 2's two truthiness controls ended on a
  float call and could not hold; both are reordered).
- `O`: a `loop while true:` loop, in a function or at module level, run in
  the `osr` tier (`EIGS_JIT_OSR_THRESHOLD=1`), **whose only exit is a
  `return` placed right after the claimed ops** (`if <done>: return <r>`; at
  module level, `print of <r>` first). The OSR thunk's record holds only its
  last entry, and with a `loop while <cond>:` header that entry is always the
  final condition check, which exits through the header whether or not the
  body ever ran natively. With the return inside the body, the only way the
  last entry ends at the return sentinel is to run the whole body natively
  first.

The `L`, `F` and `O` rows (44 in the MAP) cover every JIT-emitter and leaf
arm that holds a numeric site (the inventory's `## Numeric arms`, 20 today;
§9.2 checks the coverage): the literals (`NUM_ZERO`, `NUM_ONE`, `CONST` and
the new `INT_*`), the arithmetic, `DIV`/`MOD`, `NEG`/`NOT`/`BNOT`, the
comparisons, the bitwise ops, the conditional jumps, the field, local, name
and index stores, and the leaf's `INDEX_GET`, over ints and floats, with
overflow rows for the leaf, the function JIT and OSR.

**Tier witnesses.** A row that claims a tier must prove the tier ran its
operation; otherwise it is **VACUOUS**, a FAIL with its own counter. The
witness line is `witness: <kind> <chunk>... [<OP>]` (a `leaf` or `leaf-gen`
witness may name several helpers, each of which must hold), followed by
`ops: <OP>...`, the opcodes whose JIT or leaf arm the row exercises:

| kind | holds when (read from the branch run) |
|---|---|
| `none` | no claim (shape `S`) |
| `leaf <fn>` | in every tier, the normal run's `EIGS_JIT_HOT` table has no entries for `<fn>`, and the `trace` run (leaf off) has K >= 1: the leaf computed every call |
| `leaf-gen <fn>` | the normal run and the `trace` run both show the same K >= 1 entries: every call took the generic path (the scanner refused the chunk, or the leaf bailed) |
| `fn <fn>` | in the default and `osr` tiers, `<fn>`'s row has `jit yes` and `adv RET`: its last call ran natively to its return |
| `fn-stop <fn> <OP>` | `jit yes`, and the opcode at offset `adv` of `<fn>`'s bytecode (`EIGS_DUMP_BC=1`) is `<OP>`: the thunk handed back at `<OP>`, by a compile stop or a guard bail |
| `osr <chunk>` | in the `osr` tier, `<chunk>`'s row has `osr yes` and `oadv == len`: the OSR thunk's last entry reached the return sentinel (jit_advance -1, which `EIGS_JIT_HOT` prints as the chunk length, jit.c:244), so it ran the whole body natively on the way. Round 2's form (`oent + oadv` past `JUMP_BACK`) is withdrawn: the critic's plant ran native `INDEX_SET` 0 times and still passed it |
| `osr-stop <chunk> <OP>` | `osr yes`, `oadv != len`, and the opcode at `oent + oadv` is `<OP>`: every entry handed back at `<OP>` |

Why `EIGS_JIT_HOT` and not only `EIGS_JIT_STATS`/`EIGS_JIT_STOPS`:
`STATS` counts are process-wide (`scanned`, `compiled`), and `STOPS` records
where each compile's prefix ended. Neither says whether a run executed the
operation natively. `HOT` records, per chunk, the last run's native advance
(`adv` for the function thunk, `oadv` from `oent` for the OSR thunk, jit.c:
237-245), which is exactly that. `phase2_check.sh` reads all three: `STATS`
must show `compiled >= 1` for an `fn`/`osr` claim, and for a `-stop` claim
whose stop is a compile stop, `STOPS` must name `<OP>`. The leaf has no
counter; its witness is the entry count, because both generic call paths
count an entry (vm.c:2617, vm.c:4353) and the leaf path never does.

**Calibrated on the main binary: every kind holds on its honest row and is
VACUOUS on a plant where the claimed op did not run as claimed** (design
round 3; a scratch model of the predicates read `EIGS_JIT_HOT` and
`EIGS_DUMP_BC`; the `osr` pair also counted native `jit_helper_index_set`
calls under gdb, with the critic's `gdbcount.gdb`):

| kind | honest row (main) | evidence | plant | evidence |
|---|---|---|---|---|
| `leaf sq` | `define sq(x) as: return x * x`, one call with 1.5 | `sq normal=0 trace=1`: HOLDS | the body split into two statements (not leaf-eligible) | `sq normal=1 trace=1`: VACUOUS |
| `leaf-gen nth` | `define nth(xs, i) as: return xs[i]`, called on a string (the leaf's `INDEX_GET` bails) | `nth normal=1 trace=1`: HOLDS | called on a list (the leaf computes it) | `nth normal=0 trace=1`: VACUOUS |
| `fn keep` | `t is q / return t`, 60 calls with 2.5 | `keep jit=yes adv=RET`: HOLDS | `zz is [q]` first (the scanner stops at `LIST`) | `keep jit=no stop=LIST`: VACUOUS |
| `fn-stop cat ADD` | `t is a + b / return t`, 60 calls with two strings (the `ADD` guard bails) | `cat jit=yes adv=11`, offset 11 is `ADD`: HOLDS | 60 calls with two floats | `adv=RET`: VACUOUS |
| `osr fill` | the critic's `osr_ret`: `loop while true: (xs[i] is big / i is i + 1.0 / if i >= n: return xs)` | `osr=yes oadv=123 len=123 oent=37`; 3 native `INDEX_SET` helper calls: HOLDS | the critic's `osr_ret_PLANT2`: `s is s + "a"` first in the body | `oadv=20 len=157`; 0 native calls: VACUOUS |
| `osr fill`, round 2's shape | `loop while i < n:` (the critic's `osr_index_set`) | 3 native calls, but no sentinel: VACUOUS under the new rule | `zz is [i]` first (`osr_index_set_PLANT`) | 0 native calls; `oent + oadv` = 109, past `JUMP_BACK` at 106: the round-2 rule PASSED it; the new rule is VACUOUS |
| `osr-stop g ADD` | `loop while true: (s is s + "a" / i is i + 1.0 / if i >= n: return s)` | `oent=33 oadv=20`, offset 53 is `ADD`: HOLDS | `s` a float (`s is s + 1.5`) | `oadv=122=len` (the sentinel): VACUOUS |

The witness uses only existing diagnostics: nothing in production changes so
a test can observe it.

**What the witnesses expect in round 1.** The JIT and the leaf bail on an
int that meets an arithmetic, comparison, bitwise or index op, and refuse an
int literal, until round 5 (§4), so such a row's honest witness is
`fn-stop`, `osr-stop` or `leaf-gen`: it proves the guard fired (or the
scanner refused) and the interpreter produced the row's output. An int that
only moves, into a local, a field, a list element or a module binding,
passes through the JIT's C helpers and the leaf's borrows, so those rows
(`N1.fn-int-local`, `N1.fn-dot-fields`, `N1.osr-global-int-store`,
`N5.osr-index-set`, `N1.leaf-dot-get`) have native witnesses already in
round 1. A float row's witness is native too: it proves the float meaning of
`NUM_ZERO`/`NUM_ONE`/`CONST` survived in the JIT and the leaf. Round 5 flips
the int witnesses to native, one row at a time, and each flip is a
deliberate edit of the row.

### 9.2 `tools/phase2_check.sh [--through <commit>] <tag-binary> <branch-binary>` (R1.1 builds it)

**The landed-round filter.** Each MAP row names the commit that makes it
pass (`[R1.3]`; a row needing two commits names both, `[R2.1/R2.4]`, and
lands with the later). `--through Rk` selects the rows that have landed by
Rk, in the order R1.1 < ... < R1.5 < R1.6a < R1.6b < R1.6c < R1.6d <
R1.6e < R1.6f < R1.6g < R1.6z < R1.7 < R1.8 < R2.1 < ... < R2.6 < R3; controls
run in every mode; the default is the whole plan. A round is checked against
exactly its landed rows, so R1.3's check cannot fail on an R1.7 row, and the
final check runs all of them. `--baseline` is consumed only by R1.1, R1.2, and R2.1, whose tables include `corpus-diff`; `--smi-trap` is consumed only by R1.1 and R1.2, whose tables include `smi-trap`. Supplying either flag to any other `--through` round is an error. R3.2 has no gate that reads a baseline, so the phase2 job does not build one. Each round has a non-zero set of its own rows,
or a mechanical guarantee stated here, which `--through` runs instead of
failing on zero rows:

| round | its own MAP rows | its gates, or the mechanical guarantee |
|---|---:|---|
| R1.1 | 0 | mechanical: the compile errors (223 sites), the C slot test (§2.5; `examined` equals the derived classifier count), plant 1, the int-source check, and the differential over the suite's `.eigs` corpus |
| R1.2 | 0 | mechanical: the compile errors (464 sites), the int-source check, and the differential over the suite's `.eigs` corpus (behaviour-preserving) |
| R1.3 | 51 | `gate.N5.iterator-metadata` |
| R1.4 | 14 | |
| R1.5 | 7 | |
| R1.6a | 0 | mechanical: C reader test (`tools/phase2_readers.sh`) and the per-builtin table (§9.4) |
| R1.6b | 9 | per-builtin table |
| R1.6c | 1 | per-builtin table |
| R1.6d | 2 | per-builtin table |
| R1.6e | 1 | `N5.audio-channel-domain` (R1.6e-D1); mechanical: per-builtin table, `gate.N5.q7-readers` through the no-SDL amalgamation, and the pre-registered `gate.N13.audio-buffer-boundary` / `gate.N5.gfx-byte-boundary` actual-client fixtures (all compiled and executed here and at every later `--through`) |
| R1.6f | 3 | R1.6f-D1 shared store handle refusals; R1.6d-D1 net_send byte refusals; mechanical: per-builtin table and the `gate.N5.net-byte-boundary` actual-client socketpair fixture (R1.6f-D2; compiled and executed here and at every later `--through`) |
| R1.6g | 5 | per-builtin table, including the new N9 rows |
| R1.6z | 0 | mechanical: bridge-token deletion compile and final full table |
| R1.7 | 13 (11 change rows, 2 invariant controls) | `gate.N14.db-param-exact`, `gate.N6.const-dedup-bits` (R1.7-D3/D4) |
| R1.8 | 0 | `gate.N7.embed-int` (the embed smoke test), the executed doc fences (suite [89]/[90]), the LSP and lint suite sections |
| R2.1 | 0 | mechanical: the C slot test's NaN-payload rows, plant 2 and the JIT NaN fixtures; ordinary three-tier STOP-R21-1 threshold agreement is `false` (no program can make a NaN before R2.2; RULING R21-1) |
| R2.2 | 9 | |
| R2.3 | 3 (1 change row, 2 invariant controls) | R23-1: JSON/int public refusals preserve the accepted reader contract; separate encoder return-failure and no-mutation proofs discriminate the writer change |
| R2.4 | 6 | |
| R2.5 | 6 | |
| R2.6 | 6 (3 change rows, 3 invariant controls) | R23-1: pcm16 NaN, the `when` ordinal and the `numerical_grad` waiver case were already closed on `aed64ce3`; suite [0fz] (`tests/test_phase2_r26_residue.eigs`) pins pcm16 saturation and no partial result, and under the ASan lanes' float-cast-overflow it is the base-red half of the `when`/`at` casts; `net_send` stays pinned by `gate.N5.net-byte-boundary` |
| R3 | 23 (20 change rows, 3 invariant controls) | `gate.O1.oracle-floor`, `gate.O2.predicate-floors` (both `make observer-oracle EXPECT=ieee,int64` with an empty `oracle_expect.txt`); R3.0 (design round 3) sequences R3.0-I (the instrument PR), R3.1 = arm R3-STD (19 change rows, the three invariants), R3.2 (`O3.ocfg-no-hlow`), R3.3 (#1580's experiment: no rule adopted, the float twin withdrawn, so it has no MAP row and no gate of this checker and is not in `ROUNDS`; its own gate was the experiment's registered decision rule) and R3.4 (#1419, not built in Phase 2); R3.1 and R3.2 are in `ROUNDS` |

(The counts are the MAP's at this commit; `phase2_check.sh` derives them, and
fails if a round named here has neither rows nor its mechanical gates.)

- **Rows** live in `tests/phase2/rows/<id>.eigs`. Each has a header
  `# ROW: <id>`, `# ITEMS: N1 N2`, `# EXPECT-RC: <n>`, `# SHAPE: S|L|F|O`,
  `# WITNESS: <kind> <chunk>... [<OP>]`, `# OPS: <OP>...`, plus `<id>.out`
  (the exact branch stdout). Controls live in `tests/phase2/controls/`.
  A row that needs a capability build adds `# PROFILE: server|db|zlib`. The
  checker then runs it on `$TAG_BIN_<P>`/`$BRANCH_BIN_<P>`, the per-builtin
  table's matched builds (ruling A3), after each prints `profile-ok` from its
  `_profiles/<p>.eigs` witness. An unset or wrong build is a population
  failure; a row never rewrites its own binary path (R1.6f-D4).
- **Population:**
  - the row set is the directory listing (it cannot drift from a list);
  - every row id appears in MAP.md and every MAP id has a file (both
    directions), with the same shape and witness;
  - every item in the fixed list (N1-N14, N4b, A, B, T1, O1-O4, transcribed
    from #1758 Revision 1) has at least one row;
  - the `ops:` of the `L`, `F` and `O` rows together cover every
    JIT-emitter arm and leaf-evaluator arm that holds a numeric site, read
    from the inventory file's `## Numeric arms` (15 emitter arms and 5 leaf
    arms today, each with its opcode chain; an arm is covered when some
    row's `ops:` names an opcode of its chain that the row runs natively or
    stops exactly at; the MAP's shaped rows cover all 20);
  - zero rows is a FAIL, except a mechanical round under `--through`
    (the table above), which runs its named gates instead.
- **Tiers:**
  - `off` = `EIGS_JIT_OFF=1`;
  - `default`;
  - `osr` = `EIGS_JIT_OSR_THRESHOLD=1`;
  - `trace` = `EIGS_TRACE=<scratch>/t.tape` with the default JIT. The leaf
    evaluator is off under trace (§4.5), so this tier is the **leaf
    differential**: every `.eigs` row must print exactly what it prints in
    the other tiers, so an `L` row compares the leaf with the generic path
    on its int, float or overflow program. (`sh` rows that set `EIGS_TRACE`
    themselves skip this tier.)
  - Every run is bounded at 30 s, with `</dev/null` and a fresh scratch
    cwd. Use the runner's probe (`timeout`, else `gtimeout`), never a bare
    `timeout`: macOS runners lack coreutils (`.claude/rules/test-suite.md`).
    These knobs are the ones jit.c reads (jit.c:2501-2509, 4524).
  - Each `L`/`F`/`O` row runs once more per claimed tier on the branch with
    `EIGS_JIT_STATS=1 EIGS_JIT_STOPS=1 EIGS_JIT_HOT=1` (and `EIGS_DUMP_BC=1`
    for a `-stop` or `osr` claim) to read its witness.
- **Verdicts per row and tier:**
  - branch PASS = rc equals EXPECT-RC and stdout byte-equals `.out`;
  - tag FAIL = not that;
  - VACUOUS = the branch passed but the witness does not hold;
  - rc 124 is the named verdict `TIMEOUT` and rc >= 128 is `SIGNAL`. Both
    are a FAIL on the branch; on the tag they count as `tag_fail` and are
    also shown in their own counters.
- **Output, one line per tier:** `tier=<t> examined=N rows tag_fail=N
  branch_pass=N vacuous=0 tag_timeout=K tag_signal=K`, then `controls=M
  both_pass=M`, `witnessed=W` (the rows whose witness held),
  `controls_witnessed=C controls_vacuous=0` (shaped controls must prove their
  tier on the branch too), and an environment banner (both binaries' `--version` and sha256).
- **Exit 0** iff in every tier examined == tag_fail == branch_pass > 0
  (or, for a mechanical round under `--through`, its named gates pass),
  vacuous == 0, the controls all pass on both, and the population checks
  pass.
- **Calibration** (one-time, in the commit that adds it):
  - tag passed as both binaries: `branch_pass=0`, exit 1;
  - one `.out` corrupted: exit 1, naming the row;
  - an empty rows directory: exit 1;
  - a MAP id with no file, and a file with no MAP id: exit 1 each;
  - a `leaf` row run against a scratch build whose leaf scanner returns
    early (`chunk_scan_leaf_accessor` never sets the flag): `vacuous=1`,
    exit 1;
  - an `fn` row whose function is called 10 times instead of 60: `vacuous=1`
    (the JIT never compiled it);
  - an `L` row run against a scratch build whose leaf `MUL` arm computes
    `a * b + 1`: the `trace` tier differs from the others, exit 1, naming
    the row;
  - **one negative plant per witness kind, each a row where the claimed op
    did not run as claimed** (the rows of §9.1's calibration table, which
    this design ran on main): `leaf` (the helper split into two statements),
    `leaf-gen` (the helper computed by the leaf), `fn` (an unsupported op
    before the claimed one), `fn-stop` (the claimed op runs natively), `osr`
    (the critic's `osr_ret_PLANT2`: a string concat ahead of the claimed op,
    0 native `INDEX_SET` calls), `osr-stop` (the claimed op runs natively to
    the sentinel). Each must give `vacuous=1`, exit 1, naming the row;
  - `--through R1.2` on a tree with no R1.1/R1.2 rows: exit 0 by the
    mechanical gates, `mapped=0`; and with the int-source check planted (a
    production `slot_from_int(count)` call): exit 1.

**As built in R1.1** (`tools/phase2_check.sh`, a wrapper over
`tools/phase2_check.py`, whose docstring is the reference):
- **Controls land with R1.3**, the first round with rows of its own. Under a
  mechanical `--through` they are not required: their witnesses are about
  ints (`ctl.N1.fn-int-truthiness` expects the int call to bail), which
  cannot hold before an int exists.
- **The leaf witness is read in the default and `osr` tiers.** With
  `EIGS_JIT_OFF=1` the hot table counts no call at all (probed on the R1.1
  binary: a function called 60 times has no row), so the `off` tier cannot
  witness either way.
- **The token gate** checks, in every mode, that each token a landed round
  deleted (2.7) occurs in no code line of `src/` or `tests/` C files.
  (Until the second R1.1 fix round it ran only in the mechanical rounds;
  it runs in every mode now, as this line said.)
- **The inventory gate** runs in every mode too:
  `tools/phase2_inventory.py --check` must PASS, so a slot classifier with
  no reviewed disposition row fails the check, and so does a committed
  `docs/design/phase2-inventory.txt` that is not exactly the generated
  file (#1804: nothing ran the inventory's verdict, and the committed file
  had gone stale).
- **The corpus differential** is `tools/phase2_corpus_diff.sh <baseline>
  <branch>`: both binaries run every `.eigs` under the branch tree's
  `tests/` from the branch tree's `src/` (the suite's cwd), so the file and
  whatever it loads by a relative path are the same bytes for both; only
  the binary and its stdlib differ. A file only the branch has (a new
  fixture) is counted as `new`; one only the baseline has is a DELETED
  failure. R1.6a declares `tests/phase2/builtins/` in
  `tests/phase2/corpus_exclude.txt`: those programs are owned by
  `tools/phase2_builtins.sh`, which provides their fixtures, observation
  hooks, matched capability profiles and stdin. The corpus applies the same
  declared directory exclusions to both inventories and reports their paths,
  counts, owners and reasons. Unsafe, overlapping, stale or ownerless
  declarations, and a zero remaining population, fail. This file is the sole
  ownership list: JIT/OBS, replay, the Phase 2 corpus differential, the full
  Valgrind corpus and the road fixture walker all use
  `tools/phase2_corpus_exclude.py`. Each filters its broad population before
  narrowing to its existing subset, reports the excluded count and rejects a
  declaration that excludes zero files. These probes remain covered by §9.4's
  table gate and its once-only calibration plants.

  **As corrected in the R1.1 fix round** (the critic's plants B
  and D passed the first version):
  - each binary runs each file TWICE. A file is deterministic when the
    baseline's two runs agree, and then any branch run that differs is a
    DIFF: a branch that is wrong on every other run is wrong;
  - randomness runs LIVE with a pinned seed. The runtime has no seed flag
    or variable, so the tool builds an `LD_PRELOAD` shim. The drand48
    self-seed is `srand48(tv_sec ^ tv_nsec ^ getpid())` from a
    `CLOCK_MONOTONIC` reading taken just before; the shim records each
    thread's last such reading and pins a seed equal to that formula,
    whatever its value, while a script's `seed_random of N` passes
    unchanged. (The first fix round's shim pinned seeds >= 2^20 instead,
    and the self-seed falls below that: 5 of 3,000 draws went unpinned; the
    second round's pinned 3,000 of 3,000.) libc `rand()`, which
    `audio_noise` draws from and `main()` seeds with `srand(time(NULL))`,
    is pinned at every `srand` call. `random_hex` reads `/dev/urandom` by
    design and stays unpinned; the shim marks every run that opens it, and
    those files are listed (`UNPINNED`) with their verdicts. The tool
    checks the shim first (two pinned draws agree). A random builtin changed
    on the branch therefore shows wherever the corpus observes it;
    `test_system.eigs` now draws `random_int` 300 times against its bounds;
  - a tape is the last resort, for a file whose baseline disagrees with
    itself even pinned (timing, threads): the baseline records it and
    replays it twice, the branch replays it once and must match
    (`same_under_replay`). Such a file's nondeterministic builtins did not
    run live, so their behaviour is invisible there; the report lists every
    file adjudicated that way (`REPLAYED`). Files whose replays disagree with
    each other stay NONDET, also listed;
  - no blanket memory cap: only files that drive the gfx, ui or audio
    surface run under `ulimit -v 2097152` (listed as `CAPPED`).
    `handles_full.eigs` varied only because of the old blanket cap.

  **As corrected in the second R1.1 fix round** (the second critic's plants
  C and B2 passed the whole oracle while the suite went red on C):
  - each file runs under its run conditions from the one loader the suite,
    `jit_diff.sh` and `replay_diff.sh` use (`tests/suite_program_env.sh`,
    policy `tests/suite_program_env.txt`). Before, every file started in
    the default strict mode, so 14 fail-soft numeric-boundary files died at
    an early strict raise on both binaries, about 394 asserts never ran, and
    the two early deaths were counted `same`. The four files the suite ran
    with an inline `EIGS_STRICT=0` (and one with an inline
    `SDL_VIDEODRIVER=dummy`) now have rows there, so there is no second
    source;
  - a file with conditions must complete (rc 0) on both baseline runs, the
    rule `jit_diff.sh` already applied; otherwise it is INCOMPLETE and
    never compared;
  - every file whose baseline exits nonzero must be declared, with that
    code and a reason, in `tests/phase2/corpus_nonzero.txt` (32 rows: the
    runaway guard's fixture, deliberate errors, fixtures of other hosts,
    capabilities the release build lacks). An undeclared exit is
    UNDECLARED-NONZERO and a row whose file exits otherwise is STALE: both
    fail the run. So removing a file's run conditions turns the
    differential red, and so does a new test that dies early. Every
    declared file is listed with its code (`SAME-NONZERO`);
  - a timeout or a crash all four runs agree on is counted as
    `timeout_both` or `crash_both`, no longer also as `same`;
  - every run uses SDL's dummy audio device (`SDL_AUDIODRIVER=dummy`): a
    real capture device delivers samples or not by timing, so
    `test_audio.eigs` printed a SKIP on some runs, and with its conditions
    applied the two-run baseline check let it through as deterministic and
    a branch run that differed read as a DIFF.
- **The smi-trap gate** (`--smi-trap BIN`, R1.1 and R1.2) runs the same
  differential with a `make smi-trap` build as the branch; until R1.3 it
  must show no difference, because no program may make an int.
- **The calibration** is `phase2_check.sh --calibrate [--build-plants] <tag>
  <branch>`, on the fixtures in `tests/phase2/calib/`: each ends in a line
  that fails on the tag (#1740: `5.5 & 1` raises `value` on the branch and
  truncates on v0.46.0), so an honest fixture has tag_fail == branch_pass.
  `--through R1.2` cannot pass on the R1.1 tree (its token gate would find
  `VAL_NUM`, correctly), so the R1.1 run of that item is `--through R1.1`;
  the int-source plant runs against a planted copy of `src/`. Cases the
  design did not list were added for the plan-level checks (an item with no
  row, an arm no row exercises, a round with neither rows nor gates) and
  for the token gate (a reintroduced `slot_is_num`). The fix round added the
  critic's plants: the differential's A (a deterministic file prints one
  more line), B (a branch wrong on alternate runs, both phases) and D (a
  build whose `random_int` answers lo+1..hi+1), each of which must make the
  differential name the file DIFF; the int-source plants P1-P5, each of
  which the static half must name at R1.1 (at R1.2, P4 sits inside an
  allowed writer and the static half passes it); and P4 built into a
  smi-trap binary, which the dynamic half must stop. The second fix round
  added the second critic's plants C (a build whose buffer equality reads
  raw elements) and B2 (an int whose tag bits are spelled from
  `SLOT_QNAN_MASK`, which the static half does not see, on the smi-trap
  build), each of which must make the differential name a conditioned file
  DIFF; a removed policy row, which must be UNDECLARED-NONZERO; a ledger row
  for a completing file (STALE); a conditioned file that does not complete
  (INCOMPLETE); and the inventory gate's plants (`vm.c:critic_new_reader`
  with no disposition row, and a stale committed inventory). A restricted
  run (the calibration's file list) prints `RESTRICTED` and exits 3, never
  PASS.
  The calibration is a `tools/selftests.d/` row (`phase2_check.py
  --selftest`, which builds v0.46.0 and the four planted binaries itself):
  it runs when the checker or its fixtures change, and nightly, never on
  every suite or CI run (docs/PRINCIPLES.md 5: a check proves it fires once,
  when it is written or changed).

### 9.3 `tools/phase2_plants.sh` (round 1 builds it; detached, about 7 release builds)

Each plant:
1. `git archive HEAD` into a scratch dir (no `.git`);
2. applies one `sed`, asserting the original text occurs exactly once before
   and the planted text after (a plant that did not apply is `BROKEN`);
3. builds the release with plain `make`, once at a time, `timeout 1500`;
4. runs **its named check** and requires the check's own FAIL line naming
   the row (keyed on the gate's message, not on a nonzero exit, §179).

Verdicts: `KILLED`, `SURVIVED`, or `BROKEN` (patch, build or timeout).
Output: `plants=7 killed=7 survived=0 broken=0`; exit 0 only for exactly
that.

| # | plant | where | named check that must turn RED |
|---|---|---|---|
| 1 | an int that fits inline stored boxed | `eigs_container_slot` (or `slot_from_int`) skips the small-int rule and stores a `VAL_INT` box | `tests/phase2/slot_layer.c`: every canonicalizing writer of §2.1, driven with every boundary value, must give tag 0xFFFA inside ±2^47 and a box outside. No program row can see this plant (§2.1: everything compares by value), so the round-0 claim that `N1.canon-eq` would turn red is withdrawn; that row now pins only semantics |
| 2 | a NaN stored raw in a slot | `slot_from_f64` without the canonical branch | row `N12.nan-payload-tags` (`f64_from_bits` of every tag-spelling payload into a variable, list, dict and buffer; `type of` each is "num", under ASan in the plant build) |
| 3 | a writer accepting a non-finite value | the refusal inside `eigs_json_encode_value` deleted; separately inside the store encoder | rows `N13.json-refuses-inf` and `N13.store-refuses-nan` (raise `value`, and nothing written: the store row re-reads the record count) |
| 4 | `+` wrapping on overflow | the SMI+boxed add path uses wrapping `uint64` add | row `A.add-overflow-raises` (`9223372036854775807 + 1` raises `value` naming `+`) |
| 5 | `-INT64_MIN` wrapping | `CASE(NEG)`'s int arm without the INT64_MIN check | row `N4b.neg-min-raises` |
| 6 | `num_type of 3.0` returning "int" | `num_type` answers "int" for an integral float | row `N7.num-type-float` |
| 7 | a v6 tape accepted | the version check accepts 6 | row `T1.v6-refused` (the committed v6 fixture must exit nonzero naming version 6) |

Each plant is transverse (§100): deleting its named check's assertion must
let the plant through. That is shown once per plant during calibration by
running the plant against a copy of the check with its assertion removed.

The tier-witness and leaf-differential plants (§9.2's calibration) belong to
`phase2_check.sh`'s own calibration, not to this list: they test the
instrument, not the semantics.

As built in R1.1, the tool holds the plants whose named checks exist: plant
1 (`slot_from_int` stores an int that fits in a real `VAL_INT` box; its named line
is `slot-layer-test: FAIL slot_from_int(0): bits ...`). Plants 2-7 join the
table in the commits that land their rows, and its output then reads
`plants=7`. Its transverse run deletes exactly the named assertion
(`if (s.u != smi(v).u)` becomes `if (0)`) and requires the plant to pass.

The R1.1 fix round added three instrument plants on the slot test, each
with its own transverse run: `arm-refusal` (`NUM_CMP`'s int refusal
deleted; named line `slot-layer-test: FAIL arm lt with an int: got ...`),
`stderr-noise` (the population scan writes a line to stderr; named line
`slot-layer: FAIL: the population scan wrote to stderr`) and
`stdout-noise` (the scan prints a line outside its grammar; named line
`slot-layer: FAIL: the population scan printed lines outside its
grammar`). The tool also fails a plant whose check writes to stderr. Like
the calibration, the plants are a `tools/selftests.d/` row (`phase2_plants.sh
--selftest`), keyed on the checks they name (the slot test, its runner and
the population scan), so they run when those change, never per suite or CI
run (docs/PRINCIPLES.md 5).

### 9.4 The per-builtin behaviour table (R1.6's gate; replaces the int-fuzz class check)

The table exercises every numeric builtin with a valid call. Integer
results can come from non-numeric inputs (`len`, `ord`, `index_of`,
`buf_len`, `scan_ints`, `read_bytes`); other calls need a valid handle or
shape (`shared_size`). Feeding every builtin a bare int cannot classify
those results.

**R1.6a amendments**, pre-registered before migration and recorded with the
orchestrator's rulings in `tests/phase2/builtins/{BAR,RULINGS}.md`:

- **(a) Migration changes compare `.branch` with `.pre`, the R1.5 baseline.**
  `changes_vs_pre` is the vacuity guard; `changes_vs_tag` remains an observed
  comparison. The original release bar recorded 202 differences from
  v0.46.0 among 206 rows. After ruling R1.6a-D1 adds `read_text`, the updated
  pre-registered bar records 203 among 207. These are historical tag
  comparisons: the tag has no `num_type`, so comparing only with `.tag`
  would make the migration check vacuous. The remaining 25 rows use matched
  `server`, `zlib` or `server-db` builds, with PostgreSQL for db probes
  (ruling A3).
  The original `.pre` records came from `4ac31e67`; R1.6a checks them against
  its start, `1fd4422c`, and records the permitted #1668 file-failure or
  file-replay changes. The new `read_text` row's in-scope `.pre` is recorded
  on `1fd4422c`, where #1841/#1668 already landed, so its `changes_vs_pre`
  is `no`. Its `.tag` remains the v0.46.0 observation. The current explicit
  baseline instruction supersedes BAR.md's handoff parenthetical suggesting
  that `.tag` also be recorded on `1fd4422c`.
- **(b) Probes and expectations are files.** `builtins/<case>.eigs` is a
  program; `.branch`, `.pre` and `.tag` are exact stdout followed by a
  final `rc=<N>` line. Stderr is retained for diagnostics and is never
  compared. `cases.tsv` names secondary cases, hook and stdin fixtures;
  `rowmeta.tsv` records each builtin's profile and any earlier closure.
  Ruling R1.6a-D2 makes probes print predicates over OS-selected ports,
  handles, clocks and paths instead of those variable values themselves.
  The deterministic injected-clock witness still asserts its exact payload.
- **(c) Landed sub-rounds are declared.**
  `tests/phase2/builtins_landed.txt` holds completed `R1.6a`..`R1.6z`
  tokens, one per line (comments and blank lines allowed). Each later
  builder adds its round in the completing commit. Empty in R1.6a means
  every current row must still equal `.pre`. A row's round follows §8's
  rule applied to the file defining its inventory C function.

`tests/phase2/builtins/builtins.tsv` is checked by
`tools/phase2_builtins.sh <tag-binary> <branch-binary>`, which calls the bar's
single table checker and runner. Its checks are:

1. **Membership, both directions.** Rows equal the inventory's `## Builtins`
   list and are nonempty; `class`, `loss` and `q7` equal §6, parsed with the
   inventory's own table parser; the defining C file determines `round`.
2. **Class consistency of `.branch`.** An int-preserving result shows
   `"int"`; a float-producing result shows `"float"`; an int-requiring
   call raises `value` on a fraction and succeeds with an integral float.
   Every Q7 class named in the row is exercised. Where stdout cannot
   identify that property, a machine-readable probe header names the
   exercised path and the checker validates it. Boundary hooks assert
   delivered PCM, mixer gain/volume, an injected clock or injected events.
3. **Run.** A landed row equals `.branch`; every other row equals `.pre`.
   The tag equals `.tag`. Each run gets a fresh `EIGS_PROBE_TMP`, headless
   graphics and audio as in the suite, the recorded stdin, hooks and
   capabilities. Non-release profiles use `TAG_BIN_SERVER/ZLIB/DB` and
   `BRANCH_BIN_SERVER/ZLIB/DB`; db rows require `DATABASE_URL`. A missing
   capability or a timeout fails, rather than supplying an expectation.
4. **Vacuity.** `changes_vs_pre` is `yes` exactly when `.branch` differs
   from `.pre`. Every LOSS, int-requiring and Q7 row needs `yes`, except an
   individually recorded `closed_in` ruling (A2). That earlier closure is
   checked by requiring `.pre == .branch` on all its cases. No blanket
   waiver is allowed; `.branch` files are never edited by a builder.

A passing run prints exactly one
`phase2-builtins: PASS rows=<N> landed=<list> migrated=<M> unchanged=<U>`
line; a failure names the row and reason. `make_table.py --final` rejects
pending profile records. The same checker enforces the complete `.branch`
pathname/content set against the approved git object pinned in `make_table.py`,
read with `git ls-tree` and `git show`. A missing pin fails; the phase2 workflow
fetches it explicitly. Every changed, added or deleted path needs an exact
amendment in `tests/phase2/builtins_changes.md`, with its new SHA-256 (or
`DELETED`), orchestrator ruling and reason. Accepted amendments print their
ruling id; unlisted differences and stale amendments fail by path.

**Calibration**, once when the gate is written or changed: a `len` result
planted as `make_float(count)` turns its row red; declaring R1.6b landed
on the R1.6a build turns every b row with changes red; deleting a row and
adding a stale row fail membership in both directions; editing `class`
fails; making a LOSS row's `.branch` equal `.pre` is VACUOUS. The bar's
own plants additionally pin its fixture, profile, hook and stdin checks.
After the matched profile records are complete, `determinism.sh` records
all cases three times (including a pinned, lowered-priority run) and
compares every `.pre` and `.tag`; any unstable record fails (R1.6a-D2).
`read_text` uses the `1fd4422c` pre binary for each recording, while every
tag recording continues to use v0.46.0.

The int-fuzz sweep, if kept, is only a crash sweep: each builtin fed ints
in numeric slots must raise or return, never crash.

### 9.5 `tools/phase2_lib_diff.sh <named-commit-binary> <branch-binary>` (#1848, from R1.3)

A real-valued stdlib formula can compute in int64 through an int literal of
its own and an int argument: `rest_energy of 103` (an int speed of light)
and `poisson_pmf of [21, 5.0]` (an int `k!` denominator) raised where main
answered. A grep cannot find the second kind, so this is a differential.
- **Population:** every tracked `lib/*.eigs` module's import namespace (its
  `fn` keys), checked against the modules' column-0 `define` lines in both
  directions. A function is called once, through its own module, or through
  a module that re-exports it when its own cannot be imported alone (`ui`'s
  `ui_w_*` fragments). `lib/pkg.eigs` is the one declared non-library module
  (importing it runs the `--pkg` CLI); any other unexamined module fails.
- **Same input:** both binaries run a copy of the branch's `lib/` under a
  scratch project root, so only the runtime differs.
- **Calls, the stated range:** every int n in [-3, 110]; arity 1 calls f(n),
  arity k >= 2 the diagonal and, per position, n there with 1 elsewhere.
- **Verdict:** a call is listed when main completes it and the branch raises
  or never reaches it. For #2764, the sweep pins 18 calls where
  `int_vector_new` or `int_vector_filled` forwards a negative count to
  `buffer`, or `tensor.ones` forwards a negative dimension to `zeros`.
  Each must succeed on the named reference and raise `value` on the branch
  with the constructor and offending size or shape in the message. Every
  other listed function must be integer-domain and declared in
  `tests/phase2/lib_int_domain.txt` with its reason (decision (A)). An
  undeclared function or a declaration no call needs fails the check.
- At R1.3: 889 functions, 281,331 calls; `probability.factorial` is the one
  declaration. `rest_energy`, `poisson_pmf`/`poisson_cdf` and
  `fmt_num`/`fmt_percent` were fixed (a float constant, a float `k!`
  denominator, a float scale factor). The fixed `poisson_pmf` is
  byte-identical to main on 888 points and within 1.3e-13 of SciPy's
  `poisson.pmf` (the oracle). Calibration: the int `SPEED_OF_LIGHT` planted
  back lists `rest_energy` UNDECLARED; a declaration for `permutations` is
  STALE.
- **R1.4, N4 successful value changes.** The original OK/RAISE differential
  cannot see a changed successful remainder. The same tool now derives a
  conservative modulo-user/named-caller closure from the tracked module
  source (including private helpers), and compares JSON result values for
  its exported functions, ignoring only numeric-kind differences. Every
  changed function needs an `N4:` reason in
  `tests/phase2/lib_floor_mod.txt`; an unused declaration is STALE. The
  integer-domain raise declarations remain independent and unchanged.
  Negative boundary probes (-7 and -719469) reach weekday and civil-era
  boundaries missed by [-3, 110]. Typed probes cover the meta-interpreter's
  source/AST entry points, accepted negative numeric checksum buffers, and
  supervision's negative heartbeat observer feed as well as its return.
  The closure is conservative by name, not a full resolver; the release
  census reviews dynamic dispatch and caller domains separately. Successful
  values outside that closure remain outside this extra N4 comparison.
- **Range boundary:** ints at most 110 keep a polynomial of degree 9 in the
  caller's own ints inside int64, so a listed call points at the library.
  A literal that overflows only for larger arguments is not seen.

---

## 10. The Lua differential tool (`tools/phase2_lua_diff.py`, round 1)

**Oracle.**
`/home/jon/src/InauguralSystems/EigenScriptEcosystem/EigenLua/.ref/bin/lua`
(PUC-Rio 5.4.9, pristine).
- Checked at start with `EigenLua/tools/build_ref.sh --check-not-compat
  <bin>`. The binary argument is required; the bare form fails with
  `$2: unbound variable`. It exited 0 on this box.
- A failed check stops the run as an instrument failure (exit 2), never as
  a verdict.

**Cases.** Expressions over operands drawn from the edge set {0, ±1, ±2^31,
±(2^47 - 1), ±2^47 (the SMI boundary), ±2^53, ±(2^53 + 1), ±2^62,
INT64_MIN, INT64_MAX, 0.5, -0.0, 1e308, 2^63 as a float}. Operators:
- arithmetic `+ - * / // %`;
- unary `-`;
- bitwise `& | ~ << >>`;
- comparisons `== < <=`;
- `math.abs`, `math.floor`, `math.ceil`, `math.max`, `math.min` against
  `abs`/`floor`/`ceil`/`max`/`min`;
- `math.type` against `num_type`.

Translation: Lua binary `~` is EigenScript `^`, Lua `^` is `pow of`, and
Lua unary `~` is `~`.

String operands are excluded: Lua coerces `"10" + 1` and EigenScript does
not. That divergence is documented and not exercised.

**Comparison by value, never by text.**
- Each side prints its result in a canonical machine form. Lua uses
  `math.type(x)` plus `string.format("%d" | "%a", x)`. EigenScript uses
  `num_type` plus `str` for ints, and `f64_bits` once round 2 lands it;
  until then, float text parsed to a double by Python, whose float parsing
  is correctly rounded.
- Kind and value must match.
- A raise on both sides compares as `RAISE` (for example Lua `n//0` "attempt
  to perform 'n//0'" against EigenScript `value`).

**Deliberate divergences**, each a rule with its own counter, never a skip:

| rule | Lua 5.4.9 (probed) | EigenScript | how the tool checks it |
|---|---|---|---|
| (A) | `math.maxinteger + 1` gives `-9223372036854775808` (wraps) | raises `value` naming the operator | the tool computes the exact result in Python (arbitrary precision); when Lua's int result differs from it, EigenScript must raise |
| N6 | prints `%.14g` (`0.3`, `1e+15`, `-nan`) | Python `repr` (`0.30000000000000004`, `1000000000000000.0`, `nan`) | values compared by bits; EigenScript's text is checked against Python `repr` separately (Python is the N6 oracle, not Lua) |
| (B) | `type(3)` is "number", `math.type(3)` is "integer", `math.type("3")` is nil | `type of 3` is "num", `num_type of 3` is "int", `num_type of "3"` is null | name mapping number to num, integer to int, nil to null |
| N4b | `-mininteger`, `math.abs(mininteger)` and `mininteger//-1` all give mininteger | each raises `value` | expected RAISE; `mininteger % -1` is 0 on both (no divergence) |

**Output:** `examined=N agree=N rule_A=N rule_N6=N rule_B=N rule_N4b=N
disagree=0`. It exits 1 on any unexplained disagreement or on examined=0.

**Calibration plants:**
- flip rule (A) to expect wrapping: red on the overflow cases;
- compare by text instead of value: red on the N6 cases;
- a fake `lua` that prints `float` for an int: red.

---

## 11. Decided questions (Q1-Q8)

Q1-Q6 were open in round 0. They were decided on 2026-10-14 by the
standard answer, each verified by probe, in
[#1758 (comment)](https://github.com/InauguralSystems/EigenScript/issues/1758#issuecomment-6171744498).
The owner may overrule any of them; until then this design follows them.

- **Q1, N5's scope: DECIDED.** The parameter's meaning decides, not the C
  type.
  - Integer-valued parameters (indices, counts, sizes, byte values,
    handles, ports, seeds) follow N5: `1.5` raises `value`. Lua:
    `string.sub("abc", 1.5)` raises "number has no integer representation".
  - Continuous parameters (gfx coordinates and sizes, colour channels,
    durations, audio gain) accept floats; where the C API needs an int, the
    conversion rounds to nearest, replacing truncation toward zero (SDL3's
    float coordinates, LÖVE's numeric drawing API).
  - Applied: §6's rows (16 moved from other to int-requiring; byte
    consumers no longer wrap), `eigs_byte_arg`, `eigs_int_arg_range`, and
    the Q7 readers (§2.6), R1.6 (§8).
- **Q2, an int stored into float storage: DECIDED.** Convert with IEEE
  round-to-nearest, documented as the container's contract (Python
  `float(2**53+1)`, numpy, JS `Float64Array`). Applied: `buf_set`,
  `buf_from_list`, `copy_into`, `set_at` on a buffer, `stream_write`; the
  inventory's `buffer_read_num` sites keep their token (§2.3a).
- **Q3, the embed API: DECIDED, Lua's C API.** `eigs_value_as_num(int)`
  converts (lossy above 2^53, like `lua_tonumber`); add
  `eigs_value_new_int`, `eigs_value_as_int` (succeeds only for an exact
  int64, with a success flag, like `lua_tointegerx`) and `eigs_value_is_int`
  (like `lua_isinteger`); `EIGS_TYPE_NUM` covers both kinds (like
  `LUA_TNUMBER`). Applied: R1.8; the 48 `eigs_value_as_num` sites keep
  their token (§2.3a).
- **Q4, `round`: DECIDED.** Keep half away from zero (C and Rust `round`);
  the result is an int when it fits int64 and a float otherwise, like Lua's
  `math.floor`/`math.ceil` (`math.floor(1e300)` stays `1e+300`). Applied:
  §6 (`round` int-preserving, LOSS), R1.6; the Q7 readers use the same
  tie rule.
- **Q5, `why is x` for an int binding: DECIDED.** An int when Δv fits in
  int64, otherwise a float. A readout never raises; (A) applies to
  operators, not to observer readouts. Applied: round 3 (O4).
- **Q6, `//=`: DECIDED.** Add it beside `/=`. Applied: R1.4.

- **Q7, a finite continuous parameter outside the C range: DECIDED**
  ([#1758 comment 6174302316](https://github.com/InauguralSystems/EigenScript/issues/1758#issuecomment-6174302316)).
  It follows the quantity it represents:
  - geometry (coordinates and sizes): clip in float space against the
    drawable area, then round to nearest. Saturating each argument
    separately is wrong: `gfx_rect of [-3e9, 0, 6e9, 10]` would cover half
    the screen instead of all of it;
  - bounded quantities (colour channels, gain, volume): clamp to the domain;
  - unbounded magnitudes the C call cannot honour (durations, sleeps): raise
    `value`, naming the builtin (Python's `time.sleep(3e12)` raises
    `OverflowError`).
  - Applied: the builtin table's validated `q7` column (§6); the readers
    `eigs_geom_shape`, `eigs_bounded_arg`, `eigs_magnitude_arg` (§2.6),
    landing in R1.6. Two classifications this design made inside the
    decided categories: a window size (`gfx_open`) and a measurement's
    scale (`gfx_text_width`/`height`) have no drawable area to clip against,
    so they are magnitudes.
- **Q8, NaN in an ordering: DECIDED** (same comment). IEEE 754-2019
  `totalOrder`: the canonical (positive, quiet) NaN sorts after +inf,
  deterministically, in `sort` and `sort_by` (numpy's `sort` and Rust's
  `f64::total_cmp` give the same order); `min` and `max` propagate NaN
  (IEEE 754-2019 `minimum`/`maximum`). Lua and Python produce a garbage
  order here (probed for #1758: Lua's `table.sort` left a list holding NaNs
  unsorted without an error). Applied: R2.2, when NaN first becomes
  reachable; rows `N11.sort-total-order` and `N11.min-max-nan`.
  **RULING R22-1** extends that order to mixed kinds: `-0.0` precedes
  `{int 0, +0.0}`, whose members are equivalent and stable in input order.
  Canonical NaNs are equivalent and stable after +inf. `min`/`max` follow
  the same signed-zero order, keep the first equivalent winner and
  propagate NaN. Exact nonzero mixed comparisons and numeric equality are
  unchanged. This replaces R1.7's signed-zero tie expectation without
  weakening stability among equivalent elements. Ordinary regression
  `tests/test_ieee_order_1758.eigs` exercises the STOP witness, all six
  mixed-zero permutations, the reductions and stable NaN keys in three tiers.


## 12. R1.2 verification notes

The fix round merged `origin/main` at `540f0bcf` before measuring. It keeps
`VAL_DICT = 7` after main's removal of `VAL_JSON_RAW`, with `VAL_INT` still
appended. Main's taped `audio_noise` is included: the merged replay gate
reported `258 programs record+replay; 21 at the documented boundary;
0 nondeterministic; 1 ledgered`, confirming the retired `test_audio` row.

**Float cost.** The former three-probe report missed for-in and boxed-index
costs. `tools/phase2_cost.sh BASE CAND` now derives its in-repo workloads
from `codspeed.yml`, deduplicates tier aliases and measures every workload
with the JIT on and off. The CodSpeed list now includes all tracked
`bench/*.eigs` and `tests/bench_*.eigs` files. A Git-derived coverage check
rejects missing or stale entries; unsupported commands also fail before
measurement. The three planted config faults were rejected (3/3), and the
CodSpeed target check reported 19 declared targets with its 7/7 self-test. The declared regression threshold is +0.3% Ir;
any result above +0.1% needs attribution. A failed program, sanitizer binary,
missing instruction count or different result fails the tool; only printed
elapsed milliseconds are normalized. Logs retain each run's stdout, stderr
and cachegrind data. This is the narrow, externally anchored check required
by principle 5, Checks are anchored outside the system, narrow, and few.

Same-environment release builds (gcc 13.3.0, default Makefile -O2 flags),
Valgrind 3.26.0.codspeed7, cache simulation disabled. Both columns compare
against the fresh `540f0bcf` build. The unfixed `a49ebe58` binary failed
with `workloads=15 rows=30 over_0.3pct=17 FAIL`; the corrected binary passed
with `workloads=15 rows=30 over_0.3pct=0 PASS`. Every corrected delta is
negative, so no positive delta above +0.1% needs attribution.

| workload | unfixed JIT | corrected JIT | unfixed interpreter | corrected interpreter |
|---|---:|---:|---:|---:|
| `bench/alloc_heavy.eigs` | -0.7750% | -0.8015% | -1.3411% | -1.3247% |
| `bench/conservative_observed_loop.eigs` | +2.4924% | -1.9758% | +1.2051% | -1.7020% |
| `bench/conservative_unobserved_loop.eigs` | +3.1284% | -2.4944% | +1.3736% | -2.1230% |
| `bench/dict_ops.eigs` | +0.7736% | -0.5208% | +0.7736% | -0.2752% |
| `bench/observed_loop.eigs` | +4.6862% | -3.5071% | +1.7607% | -2.7203% |
| `bench/scalar_loop.eigs` | +4.1131% | -3.1679% | +1.5824% | -2.5250% |
| `bench/string_build.eigs` | +1.0707% | -0.0827% | +0.8484% | -0.0920% |
| `bench/unobserved_armed_loop.eigs` | -0.5739% | -0.5734% | -2.6672% | -2.5973% |
| `bench/unobserved_loop.eigs` | +4.6856% | -3.5065% | +1.7599% | -2.7201% |
| `tests/bench_buf_mix.eigs` | -0.4679% | -0.4750% | -1.3133% | -1.6209% |
| `tests/bench_buf_resample.eigs` | +0.3307% | -0.1916% | -0.6375% | -1.0595% |
| `tests/bench_dmg_shape.eigs` | -0.1762% | -0.1807% | -1.5526% | -1.9744% |
| `tests/bench_idxset.eigs` | +0.2827% | -0.4619% | +0.6823% | -0.5958% |
| `tests/bench_pcm_codec.eigs` | -0.4691% | -0.4698% | -0.8728% | -1.3577% |
| `tests/bench_perf.eigs` | +0.8874% | -0.9616% | -0.1238% | -1.4599% |

Function counts and disassembly localized the remaining cost after merely
moving the four refusals: numeric views and their cleanup checks still
classified ints on float paths, and iterator metadata was read through
unnecessary facades. The corrected iterator uses the checked float reader
once per metadata slot and borrows its reference-valued iterable directly;
int metadata still reaches the named R1.3 refusal after a failed float read.
`slot_view` and valid-view cleanup now exit before int checks. Index
validation and reference acquisition remain inline. No int producer was
introduced, and the sort-key pair layout was retained.

**Integer readers and refusals.** The supplied critic harness was rerun over
all 341 supplied scenario blocks, in the interpreter, default JIT and forced
OSR tiers, with float, SMI and boxed-int inputs. Across 6,138 transcript and
exit-status files, results and statuses were unchanged from the critic's
R1.2 binary. The only 198 byte differences were heap addresses in the named
boxed-slot refusal diagnostic; comparisons retained the diagnostic, slot
tag, SIGABRT status and every other output byte. There were no unexpected
crashes. The separate C checks reported `checks=409 fails=0`, including
`sizeof(SortByPair)=16`, union payload offset 0, kind offset 8 and index
offset 12.

A focused iterator probe used the state `[[42], 0.0, 1.0]`: the two float
controls yielded 42; replacing either metadata slot with an SMI or boxed
int reached its named R1.3 refusal in both executors. Result:
`cases=10 float_controls=2 int_refusals=8 failures=0`.
A separate malformed-iterable differential agreed with the original R1.2
binary in four JIT-helper cases: two int-index refusals and two snapshot
bails, with no failures. This preserves the helper's early-return order.

**Earlier gate calibration.** The original R1.2 calibration inserted a
`VAL_NUM` token in `builtin_usleep` (token hits=1 and compile exit 2),
removed the JSON encoder's `VAL_INT` arm (compile exit 2 under
`-Werror=switch`), and removed the boxed `slot_int_value` reader (five
assertion failures). These are historical one-time fault checks, not
additional reruns in this fix round. Restored slot coverage remains
33 sites, 165 calls and 396 matrix cells with no failures.

**Builds.** Default release builds at -O0, -O1 and -O2 each exited 0 with
zero warnings. The final -O2 rebuild was byte-identical to the measured
candidate (`04c10293ab1b94b92ac5ae56063655038c3b47b8a245ab3d763ca0978682614b`).

**Completed suites.** Full release: `4289/4289 passed, 0 failed, 9 skipped`.
Full ASan with `detect_leaks=1` and no virtual-memory limit:
`4281/4281 passed, 0 failed, 8 skipped`; LeakSanitizer nonzero-exit
tally 0 and sanitizer error reports 0. Both child-script ledgers reported
0 nonzero exits. `make jit-smoke`: `JIT smoke: all cases passed.`

**GUI conditions.** An initial native-X11 JIT differential run omitted the
graphics memory cap and reported two extra OBS rows, `ui_canvas_events`
and `ui_dock`. Both examples are among the nine nonterminating GUI
comparisons already tracked by [#1823](https://github.com/InauguralSystems/EigenScript/issues/1823).
A focused check on fresh main and the candidate used X11 and dummy SDL,
REF and OBS, and a 1,500,000 KiB virtual-memory cap: all 16 runs agreed
with empty output and exit 124. These are timeout agreements, not completed
GUI comparisons. The existing ledger was retained.

A process-wide 1,500,000 KiB JIT cap changed `handles_full` on both main
and the candidate: uncapped REF/OBS each reported `spawned=255 raises=45`,
while the blanket cap caused variable earlier spawn failures. The final
JIT/replay invocations therefore apply the existing corpus graphics-source
selector to each program, exec the same release binary, and leave nongraphics
thread fixtures uncapped. Strict graphics checks use their existing child
limit. The corpus graphics ceiling is now 1,500,000 KiB too; a restricted
real-VM probe failed its ceiling assertion at the previous 2 GiB setting
and passed at the machine setting (1/1 capped program), with the expected
restricted exit 3 in both calibration runs. The temporary probes were removed.

**JIT differential.** With graphics-only caps and dummy SDL, the unchanged
ledger passed: `258 programs x {jit, osr} vs the interpreter; suite-env
completed=15; OBS examined=647 denied=12; 32 arms adjudicated; 2 ledgered`.
The nine interactive timeout agreements in #1823 remain a coverage limitation.

**Replay differential.** The unchanged fidelity ledger passed under the same
graphics-only resource policy: `258 programs record+replay; 21 at the
documented boundary; 0 nondeterministic; 1 ledgered`.

**Strict differential.** The real-X11 gate passed. Typed fixed-shape
controls: `declared=139 examined=139 passed=130 failed=0 unavailable=9
backend_absent=0 pending=0 unrun=0`. All 37 pixel rows were identical with
strict mode off; the 23 wrong-input pixel rows all raised under strict
mode, with silent=0 and misattributed=0.

**Candidate corpus.** Against fresh main, the full corpus comparison reported
`examined=458 same=452 same_nonzero=42 same_under_replay=4 nondet=1 diff=0
new=14 deleted=0 crash_both=0 timeout_both=1 conditioned=15 incomplete=0
undeclared=0 stale=0 ledger_refused=0 unpinned=1 capped=13` and PASS.
The 11 newly merged deliberate-error fixtures account for the increase
from the earlier 31 declared nonzero results to 42.

**Final Phase 2 gate.** `phase2_check.sh --through R1.2` used the fresh
main baseline and a separately built SMI-trap binary. The trap corpus
reported the same full 458-file summary as the candidate corpus, including
`diff=0 incomplete=0 undeclared=0 stale=0` and 13 graphics-only caps.
Both corpus halves passed; `mechanical smi-trap: PASS` and
`phase2-check: PASS`. The retired-token scan reported `tokens=9 files=89
hits=0`; inventory `examined=2012 classified=2012 unclassified=0`; int
source `make_int_defs=0 outside_writers=0`; slot matrix
`examined=33 calls=165 matrix_cells=396 arm_rows=32 failures=0`.
The changelog fragment check exited 0 after all fourteen malformed fragment
bullets were repaired. No push or CI run is claimed by these local results.

### R1.7 rulings and executable text oracle

R1.7-D2 permits only the mechanical N6 float-text re-render of seven frozen
probes. `tools/phase2_float_amend.py` checks numeric positions and double bits,
source-bound live kinds, exact integer spellings and every other byte. Six
probes change; json_path already has the N6 spelling. Accepted SHA amendments
and earlier authorities are recorded in `tests/phase2/builtins_changes.md`.

R1.7-D3 distinguishes CHANGE rows from `[R1.7, invariant]` controls. Actual
b6f9db38 already printed the D1 boundary literal with 15..17 round-trip digits;
printing it directly still passes. D1 and exact int text are invariants.
T1 adds 0.1 as a discriminating shortest-text witness. Every change is base-red
and every invariant base-green. Invariants run all declared branch tiers;
the older v0.46 anchor predates their already-landed contract.

R1.7-D4 keeps the signed-zero program and adds the actual constant-pool C
probe through `tools/phase2_readers.sh`: distinct indices and memcmp-exact
stored signed-zero doubles. A complete dedup-by-value plant restores both
zero-normalizing hash keys and numeric equality, and must fail that probe.

The actual shared writer is also checked by `tests/phase2/num_text.c`, Python
repr comparisons over binary64 patterns, and the same production function
linked to mini_fmt/mini_strtod. The runtime retains its inherited default
round-to-nearest floating-point environment assumption.

Cost comparisons opt in to `tools/phase2_cost.sh --n6-text`: finite value bits
and exact integer digits stay equal, changed float tokens must be Python repr,
and nonnumeric bytes/positions stay exact. The default mode stays byte strict.
This cost-only comparison cannot establish a legacy unadorned token's source
kind; the semantic gates and D2 live kind witnesses do. Corpus diffs remain
exact and are attributed individually from observed evidence.

### RULING R23-1 — R2.3 writer proofs and existing public refusals

At accepted R2.2 `2c402e2f`, `N13.json-refuses-inf` and
`N13.int-conversion-refuses` already print `value` in interpreter, default
and OSR modes: finite readers enforce these public contracts. They are
invariants under R1.7-D3, with their programs and expected output unchanged.
`N13.store-refuses-nan` remains the public change row: `value` then count0.
Separate discriminating proofs require the C JSON encoder to return failure
with the error set, and shared_set/shared_incr/store_put/store_update to
leave their external state unchanged after refusal. Each new proof is red
on the accepted base without an induced runtime fault and green at tip.
The public JSON error alone cannot prove internal failure propagation.
(Orchestrator RULING R23-1, #1758, 2026-11-02.)
