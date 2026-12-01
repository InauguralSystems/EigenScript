# Inline-cache hit-path census (#1686)

This is a census, not a repair: it deliberately changes no gate in `src/`. A **path** is a distinct consumer of a cached binding/index; the field-level population below maps 118 individual reads/writes onto 29 paths. `examined == hits == 118 > 0`; the table has 29/29 path rows.

## Derivation

Run from the repository root (the check runs exactly this command):

```sh
{ git grep -n -E '(ic|ce|c)->(starting_env|starting_ver|target_ver|slot_idx|walk_depth|env|version|slot|dict|hash|index)' -- src/vm.c; git grep -n -E 'offsetof\((EnvIC|DictCacheEntry), (starting_env|starting_ver|target_ver|slot_idx|walk_depth|dict|hash|index)\)' -- src/jit.c; } | tee /tmp/ic-population
wc -l /tmp/ic-population
# 118
```

The first grep accounts for every C read/write of `EnvIC`, `LoopIterCache`, and a probed `DictCacheEntry`; the second accounts for machine-code reads emitted through offsets. Declarations, reset-only `memset`, allocation, and layout publication are not hit paths. The full normalized command output is pinned at the end and checked byte-for-byte.

## Paths

| id | file:function and code anchor | kind | tier | gate on `main` | gate on this head | the row that reaches it |
|---|---|---|---|---|---|---|
| IC-01 | src/vm.c: jit_helper_get_name — `EigsSlot s = target->values[ic->slot_idx];` | GET | helper | flip bump invalidates shared target | `!g_vm_multithreaded` | all_paths (native miss/helper warm-up) |
| IC-02 | src/vm.c: jit_helper_set_name — `env_store_slot(target, ic->slot_idx, s);` | SET | helper | flip bump | `!g_vm_multithreaded` | all_paths/native |
| IC-03 | src/vm.c: jit_helper_set_name_local — `env_store_slot(start, ic->slot_idx, s);` | SET | helper | flip bump | `!g_vm_multithreaded` | all_paths/native local |
| IC-04 | src/vm.c: jit_helper_set_fn_name_local — `env_store_slot(target, ic->slot_idx, s);` | SET | helper | flip bump | `!g_vm_multithreaded` | all_paths/native fn local |
| IC-05 | src/vm.c: CASE(GET_NAME) — `EigsSlot s = target->values[ic->slot_idx];` | GET | interpreter | flip bump | `!g_vm_multithreaded` | all_paths/interpreter |
| IC-06 | src/vm.c: CASE(SET_NAME) — `env_store_slot(target, ic->slot_idx, s);` | SET | interpreter | flip bump | `!g_vm_multithreaded` | all_paths/interpreter |
| IC-07 | src/vm.c: CASE(SET_NAME_LOCAL) — `env_store_slot(start, ic->slot_idx, s);` | SET | interpreter | flip bump | `!g_vm_multithreaded` | all_paths/interpreter local |
| IC-08 | src/vm.c: CASE(SET_FN_NAME_LOCAL) — `env_store_slot(target, ic->slot_idx, s);` | SET | interpreter | flip bump | `!g_vm_multithreaded` | all_paths/interpreter fn local |
| IC-09 | src/jit.c: emitted GET_NAME — `emit_mov_rdx_rsi8_to_rax` | GET | emitted | flip bump of `target_ver` | emitted `g_vm_multithreaded` miss | all_paths/native; indirect_spawn crosses eval/spawn |
| IC-10 | src/jit.c: emitted SET_NAME — `emit_mov_r8_to_r10_r9_8` | SET | emitted | flip bump of `target_ver` | **none** (finding) | all_paths/native; indirect_spawn |
| IC-11 | src/jit.c: emitted SET_NAME_LOCAL — `emit_mov_r8_to_r10_r9_8` | SET | emitted | flip bump of `target_ver` | **none** (finding) | all_paths/native local |
| IC-12 | src/jit.c: emitted SET_FN_NAME_LOCAL — `emit_mov_r8_to_r10_r9_8` | SET | emitted | flip bump of `target_ver` | **none** (finding) | all_paths/native fn local |
| IC-13 | src/vm.c: loop_iter_store — `env->values[c->slot] = slot_from_int(n);` | loop | interpreter/helper | shared-env early locked return; bump is defense in depth | same shared-env early locked return | all_paths both tiers |
| IC-14 | src/vm.c: vm_dict_slot_cached — `return dict_value_slot(dict, ce->index);` | dot | helper | TLS cache; container publication policy | same | test_jit_paths dict reads |
| IC-15 | src/vm.c: dict_set_cached — `dict_value_set_slot_owned(dict, ce->index, ...)` | dot | helper | TLS cache; container publication policy | same | test_jit_paths heap field write |
| IC-16 | src/vm.c: dict_set_cached_immediate — `dict_value_rewrite_f64(dict, ce->index, num);` | dot | helper | TLS cache; container publication policy | same | all_paths numeric dot write |
| IC-17 | src/vm.c: jit_helper_local_dot_get — `vm_dict_slot_cached(target, key, h)` | dot | helper | JIT entry excluded after MT; TLS cache | same | all_paths/native local dot |
| IC-18 | src/vm.c: jit_helper_local_idx_dot_get — `vm_dict_slot_cached(dict, key, h)` | dot | helper | JIT entry excluded after MT; TLS cache | same | all_paths/native fused dot |
| IC-19 | src/vm.c: jit_helper_dot_get — `vm_dict_slot_cached(target, key, h)` | dot | helper | JIT entry excluded after MT; TLS cache | same | test_jit_paths dot |
| IC-20 | src/vm.c: jit_helper_dot_set — `dict_set_cached_immediate(target, key, h, ...)` | dot | helper | JIT entry excluded after MT; TLS cache | same | test_jit_paths dot set |
| IC-21 | src/vm.c: jit_helper_local_dot_set — `dict_set_cached_immediate(target, key, h, ...)` | dot | helper | JIT entry excluded after MT; TLS cache | same | all_paths/native local dot set |
| IC-22 | src/vm.c: CASE(DOT_GET) — `vm_dict_slot_cached(target, key, h)` | dot | interpreter | TLS cache; container publication policy | same | all_paths/interpreter |
| IC-23 | src/vm.c: CASE(DOT_SET) — `dict_set_cached_immediate(target, key, h, ...)` | dot | interpreter | TLS cache; container publication policy | same | all_paths/interpreter |
| IC-24 | src/vm.c: CASE(LOCAL_DOT_GET) — `vm_dict_slot_cached(target, key, h)` | dot | interpreter | TLS cache; container publication policy | same | all_paths/interpreter |
| IC-25 | src/vm.c: CASE(LOCAL_DOT_SET) — `dict_set_cached_immediate(target, key, h, ...)` | dot | interpreter | TLS cache; container publication policy | same | all_paths/interpreter |
| IC-26 | src/vm.c: CASE(LOCAL_IDX_DOT_GET) — `vm_dict_slot_cached(dict, key, h)` | dot | interpreter | TLS cache; container publication policy | same | all_paths/interpreter fused get |
| IC-29 | src/vm.c: CASE(LOCAL_IDX_DOT_SET) — `dict_set_cached_immediate(dict, key, h, ...)` | dot | interpreter | TLS cache; container publication policy | same | all_paths/interpreter fused set |
| IC-27 | src/jit.c: emitted LOCAL_DOT_GET — `emit_dict_cache_probe(w, slot, h, key, ...)` | dot | emitted | native entry excluded after MT; TLS cache | same, but an indirect spawn relies on native bail | all_paths/native |
| IC-28 | src/jit.c: emitted LOCAL_DOT_SET — `emit_dict_cache_probe(w, slot, h, key, ...)` | dot | emitted | native entry excluded after MT; TLS cache | same, but an indirect spawn relies on native bail | all_paths/native |

`tests/ic_paths/all_paths.eigs` is the compact row used for both interpreter and native tiers. Existing `tests/test_jit_paths.eigs` supplies polymorphic/helper dot rows. `tests/ic_paths/indirect_spawn.eigs` is the native continuation that crosses a spawn reached through `eval`; the equivalent callback boundary is what also makes `must_not_yield`, `sort_by`, and `map` material. Available plant results and explicit limitations are recorded in `docs/design/ic-hit-paths-plants.txt`.

## Design comparison and measurements

Design (a), `main`: `env_mt_invalidate_shared_caches` increments the global, builtin, every captured, and every cached module environment's `binding_version` at the 0→1 multithreaded flip. That invalidates all EnvIC consumers which compare `target_ver`: IC-01–IC-12. It does not itself cover the TLS dict paths IC-14–IC-29 (their safety comes from TLS/container/native-execution rules), and IC-13 takes its locked early return for a shared environment.

Design (b), this head: the bump is removed. Explicit C read gates cover IC-01–IC-08; an emitted read gate covers IC-09; IC-13 retains its locked early return. IC-10–IC-12 have no emitted multithreaded gate—this is the census finding, not repaired here. IC-14–IC-29 have the same non-version gates as `main`. Thus (a) covers three emitted SET paths that (b) currently does not; neither design's version mechanism is relevant to the TLS dict cache.

Commands (five runs per checkout, interleaved by run number; `/usr/bin/time -f %e`; release builds from `make -j2`):

```sh
for n in 1 2 3 4 5; do
  for tree in /tmp/eigs-main "$PWD"; do
    /usr/bin/time -f "$n $tree observed %e" "$tree/src/eigenscript" "$tree/bench/observed_loop.eigs" >/dev/null
    /usr/bin/time -f "$n $tree getset %e" "$tree/src/eigenscript" tests/ic_paths/all_paths.eigs >/dev/null
  done
done
```

| checkout | observed_loop median (s) | hot GET/SET median (s) |
|---|---:|---:|
| `main` (`dc896c73`) | 0.01 | 0.01 |
| this head (`231010af`) | 0.01 | 0.01 |

The elapsed timer is coarse for the compact GET/SET row; equal medians must not be interpreted as proof of equal instruction cost. The comparison falsifies only regressions larger than timer/run noise.

## Checked field population

<!-- IC-POPULATION-BEGIN -->
    src/vm.c:    if (ce && ce->index < dict->data.dict.used &&
    src/vm.c:        dict_cached_key_is(dict, ce->index, key))
    src/vm.c:        return dict_value_slot(dict, ce->index);
    src/vm.c:    if (ce && ce->index < dict->data.dict.used &&
    src/vm.c:        dict_cached_key_is(dict, ce->index, key)) {
    src/vm.c:        dict_value_set_slot_owned(dict, ce->index, slot_from_heap(val));
    src/vm.c:    if (ce && ce->index < dict->data.dict.used &&
    src/vm.c:        dict_cached_key_is(dict, ce->index, key)) {
    src/vm.c:        return dict_value_rewrite_f64(dict, ce->index, num);
    src/vm.c:                             ic->starting_env == start &&
    src/vm.c:                         ic->starting_ver == start->binding_version, 1)) {
    src/vm.c:        Env *target = ic->walk_depth ? start->parent : start;
    src/vm.c:        if (__builtin_expect(target && target->binding_version == ic->target_ver, 1)) {
    src/vm.c:            EigsSlot s = target->values[ic->slot_idx];
    src/vm.c:        ic->starting_env = start;
    src/vm.c:        ic->starting_ver = start->binding_version;
    src/vm.c:        ic->target_ver   = target->binding_version;
    src/vm.c:        ic->slot_idx     = slot_idx;
    src/vm.c:        ic->walk_depth   = (uint8_t)depth;
    src/vm.c:                             ic->starting_env == start &&
    src/vm.c:                         ic->starting_ver == start->binding_version, 1)) {
    src/vm.c:        Env *target = ic->walk_depth ? start->parent : start;
    src/vm.c:                             target->binding_version == ic->target_ver, 1)) {
    src/vm.c:            env_store_slot(target, ic->slot_idx, s);   /* + assign_counts */
    src/vm.c:            ic->starting_env = start;
    src/vm.c:            ic->starting_ver = start->binding_version;
    src/vm.c:            ic->target_ver   = target->binding_version;
    src/vm.c:            ic->slot_idx     = slot_idx;
    src/vm.c:            ic->walk_depth   = (uint8_t)depth;
    src/vm.c:        ic->starting_env = start;
    src/vm.c:        ic->starting_ver = start->binding_version;
    src/vm.c:        ic->target_ver   = start->binding_version;
    src/vm.c:        ic->slot_idx     = slot_idx;
    src/vm.c:        ic->walk_depth   = 0;
    src/vm.c:                             ic->starting_env == start &&
    src/vm.c:                         ic->starting_ver == start->binding_version &&
    src/vm.c:                         ic->walk_depth == 0 &&
    src/vm.c:                         ic->target_ver == start->binding_version, 1)) {
    src/vm.c:        env_store_slot(start, ic->slot_idx, s);   /* + assign_counts */
    src/vm.c:        ic->starting_env = start;
    src/vm.c:        ic->starting_ver = start->binding_version;
    src/vm.c:        ic->target_ver   = start->binding_version;
    src/vm.c:        ic->slot_idx     = slot_idx;
    src/vm.c:        ic->walk_depth   = 0;
    src/vm.c:                             ic->starting_env == target &&
    src/vm.c:                         ic->starting_ver == target->binding_version &&
    src/vm.c:                         ic->walk_depth == 0 &&
    src/vm.c:                         ic->target_ver == target->binding_version, 1)) {
    src/vm.c:        env_store_slot(target, ic->slot_idx, s);   /* + assign_counts */
    src/vm.c:        ic->starting_env = target;
    src/vm.c:        ic->starting_ver = target->binding_version;
    src/vm.c:        ic->target_ver   = target->binding_version;
    src/vm.c:        ic->slot_idx     = slot_idx;
    src/vm.c:        ic->walk_depth   = 0;
    src/vm.c:    if (c->env == env && c->version == env->binding_version &&
    src/vm.c:        slot_is_smi(env->values[c->slot]) &&
    src/vm.c:        env->values[c->slot] = slot_from_int(n);
    src/vm.c:            env->assign_counts[c->slot]++;
    src/vm.c:        c->env = env;
    src/vm.c:        c->version = env->binding_version;
    src/vm.c:        c->slot = slot_idx;
    src/vm.c:                         ic->starting_env == start &&
    src/vm.c:                             ic->starting_ver == start->binding_version, 1)) {
    src/vm.c:            Env *target = ic->walk_depth ? start->parent : start;
    src/vm.c:            if (__builtin_expect(target && target->binding_version == ic->target_ver, 1)) {
    src/vm.c:                EigsSlot s = target->values[ic->slot_idx];
    src/vm.c:            ic->starting_env = start;
    src/vm.c:            ic->starting_ver = start->binding_version;
    src/vm.c:            ic->target_ver   = target->binding_version;
    src/vm.c:            ic->slot_idx     = slot_idx;
    src/vm.c:            ic->walk_depth   = (uint8_t)depth;
    src/vm.c:                         ic->starting_env == start &&
    src/vm.c:                             ic->starting_ver == start->binding_version, 1)) {
    src/vm.c:            Env *target = ic->walk_depth ? start->parent : start;
    src/vm.c:                                 target->binding_version == ic->target_ver, 1)) {
    src/vm.c:                env_store_slot(target, ic->slot_idx, s);   /* + assign_counts (#1171) */
    src/vm.c:                ic->starting_env = start;
    src/vm.c:                ic->starting_ver = start->binding_version;
    src/vm.c:                ic->target_ver   = target->binding_version;
    src/vm.c:                ic->slot_idx     = slot_idx;
    src/vm.c:                ic->walk_depth   = (uint8_t)depth;
    src/vm.c:            ic->starting_env = start;
    src/vm.c:            ic->starting_ver = start->binding_version;
    src/vm.c:            ic->target_ver   = start->binding_version;
    src/vm.c:            ic->slot_idx     = slot_idx;
    src/vm.c:            ic->walk_depth   = 0;
    src/vm.c:                         ic->starting_env == start &&
    src/vm.c:                             ic->starting_ver == start->binding_version &&
    src/vm.c:                             ic->walk_depth == 0 &&
    src/vm.c:                             ic->target_ver == start->binding_version, 1)) {
    src/vm.c:            env_store_slot(start, ic->slot_idx, s);   /* + assign_counts (#1171) */
    src/vm.c:            ic->starting_env = start;
    src/vm.c:            ic->starting_ver = start->binding_version;
    src/vm.c:            ic->target_ver   = start->binding_version;
    src/vm.c:            ic->slot_idx     = slot_idx;
    src/vm.c:            ic->walk_depth   = 0;
    src/vm.c:                         ic->starting_env == target &&
    src/vm.c:                             ic->starting_ver == target->binding_version &&
    src/vm.c:                             ic->walk_depth == 0 &&
    src/vm.c:                             ic->target_ver == target->binding_version, 1)) {
    src/vm.c:            env_store_slot(target, ic->slot_idx, s);   /* + assign_counts (#1171) */
    src/vm.c:            ic->starting_env = target;
    src/vm.c:            ic->starting_ver = target->binding_version;
    src/vm.c:            ic->target_ver   = target->binding_version;
    src/vm.c:            ic->slot_idx     = slot_idx;
    src/vm.c:            ic->walk_depth   = 0;
    src/jit.c:    w = emit_u32(w, (uint32_t)offsetof(EnvIC, slot_idx));
    src/jit.c:            w = emit_cmp_rdx_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_env));
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_ver));
    src/jit.c:            w = emit_cmpb_imm8_disp32_rax(w, (int32_t)offsetof(EnvIC, walk_depth), 0);
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, target_ver));
    src/jit.c:            w = emit_mov_disp32_rax_to_esi(w, (int32_t)offsetof(EnvIC, slot_idx));
    src/jit.c:            w = emit_cmp_rdx_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_env));
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, starting_ver));
    src/jit.c:                w = emit_cmpb_imm8_disp32_rax(w, (int32_t)offsetof(EnvIC, walk_depth), 0);
    src/jit.c:                w = emit_cmpb_imm8_disp32_rax(w, (int32_t)offsetof(EnvIC, walk_depth), 0);
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, (int32_t)offsetof(EnvIC, target_ver));
    src/jit.c:            w = emit_mov_disp32_rax_to_r9d(w, (int32_t)offsetof(EnvIC, slot_idx));
<!-- IC-POPULATION-END -->
