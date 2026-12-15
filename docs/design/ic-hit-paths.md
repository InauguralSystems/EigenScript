# Inline-cache hit-path census (#1686)

A **path** is a distinct consumer of a cached binding or index. The field population below maps each cache-field access and emitted layout use to its hit paths. Each hit carries its stable path ID. The single excluded write in `dict_cache_insert` populates the cache on a miss.

## Derivation

Run from the repository root (the check runs exactly this command):

```sh
{ git grep -n -E '(ic|ce|c)->(starting_env|starting_ver|parent_ver|target_ver|slot_idx|walk_depth|env|version|slot|dict|hash|index)|ce\[[^]]+\]\.(dict|hash|index)' -- src/vm.c src/vm_internal.h src/vm_jit.c; git grep -n -E 'offsetof\((EnvIC|DictCacheEntry), (starting_env|starting_ver|parent_ver|target_ver|slot_idx|walk_depth|dict|hash|index)\)|g_layout\.(off_dcache_(dict|hash|index)|dcache_mask|dcache_ways|g_dict_cache_tpoff|sizeof_dcache_entry)' -- src/jit.c; } | tee /tmp/ic-population
wc -l /tmp/ic-population
```

The first grep accounts for every pointer-member and array-member C read/write of `EnvIC`, `LoopIterCache`, and `DictCacheEntry`; the second accounts for machine-code reads emitted through offsets and the published dict-cache layout. Each pinned hit ends in the stable ID(s) of the path(s) that consume it. Declarations, reset-only `memset`, allocation, and layout publication are not hit paths. The full normalized command output is pinned at the end and checked byte-for-byte.

## Paths

| id | counter owner (helper/emitter) and code anchor | kind | tier | gate on `main` | gate on this head | counter | proof program | also-raises |
|---|---|---|---|---|---|---|---|---|
| IC-01 | src/vm_jit.c: jit_helper_get_name — `EigsSlot s = target->values[ic->slot_idx];` | GET | helper | flip bump invalidates shared target | `!g_vm_multithreaded` before lookup and refill | `IC-01` | `tools/ic_hitcount_check.sh` (all_paths (native miss/helper warm-up)) | none |
| IC-02 | src/vm_jit.c: jit_helper_set_name — `vm_store_cached_slot(target, ic->slot_idx, s);` | SET | helper | flip bump | `!g_vm_multithreaded` before lookup and refill | `IC-02` | `tools/ic_hitcount_check.sh` (all_paths/native) | none |
| IC-03 | src/vm_jit.c: jit_helper_set_name_local — `vm_store_cached_slot(start, ic->slot_idx, s);` | SET | helper | flip bump | `!g_vm_multithreaded` before lookup and refill | `IC-03` | `tools/ic_hitcount_check.sh` (all_paths/native local) | IC-05 IC-06 IC-07 IC-11 IC-13 — shared witness setup/continuation |
| IC-04 | src/vm_jit.c: jit_helper_set_fn_name_local — `vm_store_cached_slot(target, ic->slot_idx, s);` | SET | helper | flip bump | `!g_vm_multithreaded` before lookup and refill | `IC-04` | `tools/ic_hitcount_check.sh` (all_paths/native fn local) | IC-05 IC-06 IC-08 IC-12 IC-13 IC-14 IC-15 IC-16 IC-20 IC-22 IC-23 IC-24 IC-25 IC-26 IC-29 IC-30 — shared witness setup/continuation |
| IC-05 | src/vm.c: CASE(GET_NAME) — `EigsSlot s = target->values[ic->slot_idx];` | GET | interpreter | flip bump | `!g_vm_multithreaded` before lookup and refill | `IC-05` | `tools/ic_hitcount_check.sh` (all_paths/interpreter) | IC-06 IC-13 IC-14 IC-16 IC-24 IC-25 IC-26 IC-29 IC-30 — shared witness setup/continuation |
| IC-06 | src/vm.c: CASE(SET_NAME) — `vm_store_cached_slot(target, ic->slot_idx, s);` | SET | interpreter | flip bump | `!g_vm_multithreaded` before lookup and refill | `IC-06` | `tools/ic_hitcount_check.sh` (all_paths/interpreter) | IC-05 IC-13 IC-14 IC-16 IC-24 IC-25 IC-26 IC-29 IC-30 — shared witness setup/continuation |
| IC-07 | src/vm.c: CASE(SET_NAME_LOCAL) — `vm_store_cached_slot(start, ic->slot_idx, s);` | SET | interpreter | flip bump | `!g_vm_multithreaded` before lookup and refill | `IC-07` | `tools/ic_hitcount_check.sh` (all_paths/interpreter local) | IC-03 IC-05 IC-06 IC-11 IC-13 — shared witness setup/continuation |
| IC-08 | src/vm.c: CASE(SET_FN_NAME_LOCAL) — `vm_store_cached_slot(target, ic->slot_idx, s);` | SET | interpreter | flip bump | `!g_vm_multithreaded` before lookup and refill | `IC-08` | `tools/ic_hitcount_check.sh` (all_paths/interpreter fn local) | IC-04 IC-05 IC-06 IC-12 IC-13 IC-14 IC-15 IC-16 IC-22 IC-23 IC-24 IC-25 IC-26 IC-29 IC-30 IC-31 — shared witness setup/continuation |
| IC-09 | src/jit.c: emitted GET_NAME — `emit_mov_rdx_rsi8_to_rax` | GET | emitted | flip bump of `target_ver` | live state mode check before lookup | `IC-09` | `tools/ic_hitcount_check.sh` (all_paths/native; indirect_spawn crosses eval/spawn) | IC-10 IC-12 IC-17 IC-18 IC-19 IC-20 IC-21 IC-27 IC-28 — shared witness setup/continuation |
| IC-10 | src/jit.c: emitted SET_NAME — `emit_mov_r8_to_r10_r9_8` | SET | emitted | flip bump of `target_ver` | live state mode check before lookup | `IC-10` | `tools/ic_hitcount_check.sh` (all_paths/native; indirect_spawn) | IC-09 IC-12 IC-17 IC-18 IC-19 IC-20 IC-21 IC-27 IC-28 — shared witness setup/continuation |
| IC-11 | src/jit.c: emitted SET_NAME_LOCAL — `emit_mov_r8_to_r10_r9_8` | SET | emitted | flip bump of `target_ver` | live state mode check before lookup | `IC-11` | `tools/ic_hitcount_check.sh` (all_paths/native local) | IC-03 IC-05 IC-06 IC-07 IC-09 IC-13 IC-17 IC-18 IC-19 IC-20 IC-21 IC-27 IC-28 — shared witness setup/continuation |
| IC-12 | src/jit.c: emitted SET_FN_NAME_LOCAL — `emit_mov_r8_to_r10_r9_8` | SET | emitted | flip bump of `target_ver` | live state mode check before lookup | `IC-12` | `tools/ic_hitcount_check.sh` (all_paths/native fn local) | IC-04 IC-05 IC-06 IC-08 IC-09 IC-10 IC-13 IC-14 IC-15 IC-16 IC-17 IC-18 IC-19 IC-20 IC-21 IC-22 IC-23 IC-24 IC-25 IC-26 IC-27 IC-28 IC-29 IC-30 — shared witness setup/continuation |
| IC-13 | src/vm.c: loop_iter_store — `env->values[c->slot] = slot_from_int(n);` | loop | interpreter/helper | shared-env early locked return; bump is defense in depth | `!g_vm_multithreaded` before lookup and refill | `IC-13` | `tools/ic_hitcount_check.sh` (all_paths both tiers) | none |
| IC-31 | src/vm_internal.h: vm_observe_binding — `*slot = ic->slot_idx;` | observe | interpreter | uncached chain lookup | single-threaded, all traversed binding versions match | `IC-31` | `tests/ic_paths/IC-31.eigs` | IC-05 IC-06 — warm the binding and read it back |
| IC-30 | src/vm_internal.h: dict_cache_probe — `ce[0].dict == dict && ce[0].hash == h` | dot | helper primitive | per-thread cache | same | `IC-30` | `tools/ic_hitcount_check.sh` (`EIGS_JIT_OFF=1 src/eigenscript tests/ic_paths/all_paths.eigs` (both ways)) | IC-14 IC-16 — nested cached helper hit |
| IC-14 | src/vm_internal.h: vm_dict_slot_cached — `return dict_value_slot(dict, ce->index);` | dot | helper | TLS cache; container publication policy | same | `IC-14` | `tools/ic_hitcount_check.sh` (test_jit_paths dict reads) | IC-30 — nested cached helper hit |
| IC-15 | src/vm_internal.h: dict_set_cached — `dict_value_set_owned(dict, ce->index, val)` | dot | helper | TLS cache; container publication policy | same | `IC-15` | `tools/ic_hitcount_check.sh` (test_jit_paths heap field write) | IC-30 — nested cached helper hit |
| IC-16 | src/vm_internal.h: dict_set_cached_immediate — `dict_value_set_slot_owned(dict, ce->index, rhs);` | dot | helper | TLS cache; container publication policy | same | `IC-16` | `tools/ic_hitcount_check.sh` (all_paths numeric dot write) | IC-30 — nested cached helper hit |
| IC-17 | src/vm_jit.c: jit_helper_local_dot_get — `vm_local_property_get_owned` | dot | helper | JIT entry excluded after MT; TLS cache | same | `IC-17` | `tools/ic_hitcount_check.sh` (all_paths/native local dot) | IC-14 IC-30 — nested cached helper hit |
| IC-18 | src/vm_jit.c: jit_helper_local_idx_dot_get — `vm_dict_slot_cached(dict, key, h)` | dot | helper | JIT entry excluded after MT; TLS cache | same | `IC-18` | `tools/ic_hitcount_check.sh` (all_paths/native fused dot) | IC-14 IC-30 — nested cached helper hit |
| IC-19 | src/vm_jit.c: jit_helper_dot_get — `vm_property_get_owned` | dot | helper | JIT entry excluded after MT; TLS cache | same | `IC-19` | `tools/ic_hitcount_check.sh` (test_jit_paths dot) | IC-14 IC-30 — nested cached helper hit |
| IC-20 | src/vm_jit.c: jit_helper_dot_set — `vm_property_set` | dot | helper | JIT entry excluded after MT; TLS cache | same | `IC-20` | `tools/ic_hitcount_check.sh` (test_jit_paths dot set) | IC-15 IC-16 IC-30 — nested cached helper hit |
| IC-21 | src/vm_jit.c: jit_helper_local_dot_set — `vm_property_set` | dot | helper | JIT entry excluded after MT; TLS cache | same | `IC-21` | `tools/ic_hitcount_check.sh` (all_paths/native local dot set) | IC-15 IC-16 IC-30 — nested cached helper hit |
| IC-22 | src/vm.c: CASE(DOT_GET) — `vm_property_get_owned` | dot | interpreter | TLS cache; container publication policy | same | `IC-22` | `tools/ic_hitcount_check.sh` (all_paths/interpreter) | IC-04 IC-05 IC-06 IC-08 IC-12 IC-13 IC-14 IC-15 IC-16 IC-23 IC-24 IC-25 IC-26 IC-29 IC-30 IC-31 — shared witness setup/continuation |
| IC-23 | src/vm.c: CASE(DOT_SET) — `vm_property_set` | dot | interpreter | TLS cache; container publication policy | same | `IC-23` | `tools/ic_hitcount_check.sh` (all_paths/interpreter) | IC-04 IC-05 IC-06 IC-08 IC-12 IC-13 IC-14 IC-15 IC-16 IC-22 IC-24 IC-25 IC-26 IC-29 IC-30 IC-31 — shared witness setup/continuation |
| IC-24 | src/vm.c: CASE(LOCAL_DOT_GET) — `vm_local_property_get_owned` | dot | interpreter | TLS cache; container publication policy | same | `IC-24` | `tools/ic_hitcount_check.sh` (all_paths/interpreter) | IC-05 IC-06 IC-13 IC-14 IC-16 IC-25 IC-26 IC-29 IC-30 — shared witness setup/continuation |
| IC-25 | src/vm.c: CASE(LOCAL_DOT_SET) — `vm_property_set` | dot | interpreter | TLS cache; container publication policy | same | `IC-25` | `tools/ic_hitcount_check.sh` (all_paths/interpreter) | IC-05 IC-06 IC-13 IC-14 IC-16 IC-24 IC-26 IC-29 IC-30 — shared witness setup/continuation |
| IC-26 | src/vm.c: CASE(LOCAL_IDX_DOT_GET) — `vm_dict_slot_cached(dict, key, h)` | dot | interpreter | TLS cache; container publication policy | same | `IC-26` | `tools/ic_hitcount_check.sh` (all_paths/interpreter fused get) | IC-05 IC-06 IC-13 IC-14 IC-16 IC-24 IC-25 IC-29 IC-30 — shared witness setup/continuation |
| IC-29 | src/vm.c: CASE(LOCAL_IDX_DOT_SET) — `dict_set_cached_immediate(dict, key, h, ...)` | dot | interpreter | TLS cache; container publication policy | same | `IC-29` | `tools/ic_hitcount_check.sh` (all_paths/interpreter fused set) | IC-05 IC-06 IC-13 IC-14 IC-16 IC-24 IC-25 IC-26 IC-30 — shared witness setup/continuation |
| IC-27 | src/jit.c: emitted LOCAL_DOT_GET and DOT_GET — `emit_dict_cache_probe(w, h, key, ...)` | dot | emitted | native entry excluded after MT; TLS cache | same, but an indirect spawn relies on native bail | `IC-27` | `tools/ic_hitcount_check.sh` (all_paths/native) | IC-18 IC-28 — shared witness setup/continuation |
| IC-28 | src/jit.c: emitted LOCAL_DOT_SET and DOT_SET — `emit_dict_cache_probe(w, h, key, ...)` | dot | emitted | native entry excluded after MT; TLS cache | same, but an indirect spawn relies on native bail | `IC-28` | `tools/ic_hitcount_check.sh` (all_paths/native) | IC-18 IC-27 — shared witness setup/continuation |

`tests/ic_paths/IC-NN.eigs` is the one-process proof program for each corrected row. The runner lexically derives C function boundaries and source-level calls, following inline wrappers to the first counter-bearing function. It never combines dumps. The `also-raises` cell records legitimate co-hits from a nested cached helper or from the shared witness's setup/continuation; every other derived sibling must remain zero. Existing fixtures are reused through those program paths. `tests/ic_paths/indirect_spawn.eigs` is the native continuation that crosses a spawn reached through `eval`; the equivalent callback boundary is what also makes `must_not_yield`, `sort_by`, and `map` material. The original 30 rows were individually planted at its cache-hit arm; emitted rows used an INT3 after their guards. The exact edit, clean control, attributable signal, return code, and restoration for every row are recorded in [`ic-hit-paths-plants.txt`](ic-hit-paths-plants.txt).

The [R5 counter run](https://github.com/InauguralSystems/EigenScript/actions/runs/49045023247/job/150860217346)
recorded three IC-31 hits and two hits each on IC-05 and IC-06 in
`IC-31.eigs`. IC-08, IC-22 and IC-23 run the same assignment-heavy program.
Each recorded 149,599 IC-31 hits. The table includes those three co-hits.

## Design comparison and measurements

Binding caches skip reads and refills while the state is multithreaded. Live native thunks reload the mode before each binding probe because an indirect call can spawn. Captured environments are still promoted before the worker starts. Dictionary caches are thread-local and hold indices, not binding references.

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
    src/vm.c:    if (c->env == env && c->version == env->binding_version && | IC-13
    src/vm.c:        slot_is_smi(env->values[c->slot]) && | IC-13
    src/vm.c:        env->values[c->slot] = slot_from_int(n); | IC-13
    src/vm.c:            env->assign_counts[c->slot]++; | IC-13
    src/vm.c:        c->env = env; | IC-13
    src/vm.c:        c->version = env->binding_version; | IC-13
    src/vm.c:        c->slot = slot_idx; | IC-13
    src/vm.c:        if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == start && | IC-05
    src/vm.c:                             ic->starting_ver == start->binding_version, 1)) { | IC-05
    src/vm.c:            if (__builtin_expect(target && target->binding_version == ic->target_ver, 1)) { | IC-05
    src/vm.c:                EigsSlot s = target->values[ic->slot_idx]; | IC-05
    src/vm.c:            if (depth == 2) ic->parent_ver = start->parent->binding_version; | IC-05
    src/vm.c:            ic->starting_env = start; | IC-05
    src/vm.c:            ic->starting_ver = start->binding_version; | IC-05
    src/vm.c:            ic->target_ver   = target->binding_version; | IC-05
    src/vm.c:            ic->slot_idx     = slot_idx; | IC-05
    src/vm.c:            ic->walk_depth   = EIGS_NARROW(uint8_t, depth); | IC-05
    src/vm.c:        if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == start && | IC-06
    src/vm.c:                             ic->starting_ver == start->binding_version, 1)) { | IC-06
    src/vm.c:            Env *target = ic->walk_depth ? start->parent : start; | IC-06
    src/vm.c:            if (__builtin_expect(ic->walk_depth <= 1 && target && target != g_builtin_env && | IC-06
    src/vm.c:                                 target->binding_version == ic->target_ver, 1)) { | IC-06
    src/vm.c:                vm_store_cached_slot(target, ic->slot_idx, s);   /* + assign_counts (#1171) */ | IC-06
    src/vm.c:                ic->starting_env = start; | IC-06
    src/vm.c:                ic->starting_ver = start->binding_version; | IC-06
    src/vm.c:                ic->target_ver   = target->binding_version; | IC-06
    src/vm.c:                ic->slot_idx     = slot_idx; | IC-06
    src/vm.c:                ic->walk_depth   = EIGS_NARROW(uint8_t, depth); | IC-06
    src/vm.c:            ic->starting_env = start; | IC-06
    src/vm.c:            ic->starting_ver = start->binding_version; | IC-06
    src/vm.c:            ic->target_ver   = start->binding_version; | IC-06
    src/vm.c:            ic->slot_idx     = slot_idx; | IC-06
    src/vm.c:            ic->walk_depth   = 0; | IC-06
    src/vm.c:        if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == start && | IC-07
    src/vm.c:                             ic->starting_ver == start->binding_version && | IC-07
    src/vm.c:                             ic->walk_depth == 0 && | IC-07
    src/vm.c:                             ic->target_ver == start->binding_version, 1)) { | IC-07
    src/vm.c:            vm_store_cached_slot(start, ic->slot_idx, s);   /* + assign_counts (#1171) */ | IC-07
    src/vm.c:            ic->starting_env = start; | IC-07
    src/vm.c:            ic->starting_ver = start->binding_version; | IC-07
    src/vm.c:            ic->target_ver   = start->binding_version; | IC-07
    src/vm.c:            ic->slot_idx     = slot_idx; | IC-07
    src/vm.c:            ic->walk_depth   = 0; | IC-07
    src/vm.c:        if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == target && | IC-08
    src/vm.c:                             ic->starting_ver == target->binding_version && | IC-08
    src/vm.c:                             ic->walk_depth == 0 && | IC-08
    src/vm.c:                             ic->target_ver == target->binding_version, 1)) { | IC-08
    src/vm.c:            vm_store_cached_slot(target, ic->slot_idx, s);   /* + assign_counts (#1171) */ | IC-08
    src/vm.c:            ic->starting_env = target; | IC-08
    src/vm.c:            ic->starting_ver = target->binding_version; | IC-08
    src/vm.c:            ic->target_ver   = target->binding_version; | IC-08
    src/vm.c:            ic->slot_idx     = slot_idx; | IC-08
    src/vm.c:            ic->walk_depth   = 0; | IC-08
    src/vm_internal.h:    if (ce[0].dict == dict && ce[0].hash == h) return &ce[0]; | IC-30
    src/vm_internal.h:    if (ce[1].dict == dict && ce[1].hash == h) return &ce[1]; | IC-30
    src/vm_internal.h:    ce[1].dict = dict; ce[1].hash = h; ce[1].index = idx; | EXCLUDED (miss-path insertion)
    src/vm_internal.h:    if (ce && ce->index < dict->data.dict.used && | IC-14,IC-17,IC-18,IC-19,IC-22,IC-24,IC-26,IC-30
    src/vm_internal.h:        dict_cached_key_is(dict, ce->index, key)) | IC-14,IC-17,IC-18,IC-19,IC-22,IC-24,IC-26,IC-30
    src/vm_internal.h:        EigsSlot result = dict_value_slot(dict, ce->index); | IC-14,IC-17,IC-18,IC-19,IC-22,IC-24,IC-26,IC-30
    src/vm_internal.h:        return dict_value_slot(dict, ce->index); | IC-14,IC-17,IC-18,IC-19,IC-22,IC-24,IC-26,IC-30
    src/vm_internal.h:    if (ce && ce->index < dict->data.dict.used && | IC-15,IC-20
    src/vm_internal.h:        dict_cached_key_is(dict, ce->index, key)) { | IC-15,IC-20
    src/vm_internal.h:        EigsSlot old = dict_value_slot(dict, ce->index); | IC-15,IC-20
    src/vm_internal.h:        dict_value_set_owned(dict, ce->index, val); | IC-15,IC-20
    src/vm_internal.h:    if (ce && ce->index < dict->data.dict.used && | IC-16,IC-20,IC-21,IC-23,IC-25,IC-29
    src/vm_internal.h:        dict_cached_key_is(dict, ce->index, key)) { | IC-16,IC-20,IC-21,IC-23,IC-25,IC-29
    src/vm_internal.h:        dict_value_set_slot_owned(dict, ce->index, rhs); | IC-16,IC-20,IC-21,IC-23,IC-25,IC-29
    src/vm_internal.h:    if (!ic->walk_depth) return start; | IC-01,IC-05,IC-31
    src/vm_internal.h:    if (ic->walk_depth == 1) return parent; | IC-01,IC-05,IC-31
    src/vm_internal.h:    return parent && parent->binding_version == ic->parent_ver ? parent->parent : NULL; | IC-01,IC-05,IC-31
    src/vm_internal.h:    if (!g_vm_multithreaded && ic->starting_env == start && | IC-31
    src/vm_internal.h:        ic->starting_ver == start->binding_version) { | IC-31
    src/vm_internal.h:        if (target && target->binding_version == ic->target_ver) { | IC-31
    src/vm_internal.h:            *slot = ic->slot_idx; | IC-31
    src/vm_jit.c:    if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == start && | IC-01
    src/vm_jit.c:                         ic->starting_ver == start->binding_version, 1)) { | IC-01
    src/vm_jit.c:        if (__builtin_expect(target && target->binding_version == ic->target_ver, 1)) { | IC-01
    src/vm_jit.c:            EigsSlot s = target->values[ic->slot_idx]; | IC-01
    src/vm_jit.c:        if (depth == 2) ic->parent_ver = start->parent->binding_version; | IC-01
    src/vm_jit.c:        ic->starting_env = start; | IC-01
    src/vm_jit.c:        ic->starting_ver = start->binding_version; | IC-01
    src/vm_jit.c:        ic->target_ver   = target->binding_version; | IC-01
    src/vm_jit.c:        ic->slot_idx     = slot_idx; | IC-01
    src/vm_jit.c:        ic->walk_depth   = EIGS_NARROW(uint8_t, depth); | IC-01
    src/vm_jit.c:    if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == start && | IC-02
    src/vm_jit.c:                         ic->starting_ver == start->binding_version, 1)) { | IC-02
    src/vm_jit.c:        Env *target = ic->walk_depth ? start->parent : start; | IC-02
    src/vm_jit.c:        if (__builtin_expect(ic->walk_depth <= 1 && target && target != g_builtin_env && | IC-02
    src/vm_jit.c:                             target->binding_version == ic->target_ver, 1)) { | IC-02
    src/vm_jit.c:            vm_store_cached_slot(target, ic->slot_idx, s);   /* + assign_counts */ | IC-02
    src/vm_jit.c:            ic->starting_env = start; | IC-02
    src/vm_jit.c:            ic->starting_ver = start->binding_version; | IC-02
    src/vm_jit.c:            ic->target_ver   = target->binding_version; | IC-02
    src/vm_jit.c:            ic->slot_idx     = slot_idx; | IC-02
    src/vm_jit.c:            ic->walk_depth   = EIGS_NARROW(uint8_t, depth); | IC-02
    src/vm_jit.c:        ic->starting_env = start; | IC-02
    src/vm_jit.c:        ic->starting_ver = start->binding_version; | IC-02
    src/vm_jit.c:        ic->target_ver   = start->binding_version; | IC-02
    src/vm_jit.c:        ic->slot_idx     = slot_idx; | IC-02
    src/vm_jit.c:        ic->walk_depth   = 0; | IC-02
    src/vm_jit.c:    if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == start && | IC-03
    src/vm_jit.c:                         ic->starting_ver == start->binding_version && | IC-03
    src/vm_jit.c:                         ic->walk_depth == 0 && | IC-03
    src/vm_jit.c:                         ic->target_ver == start->binding_version, 1)) { | IC-03
    src/vm_jit.c:        vm_store_cached_slot(start, ic->slot_idx, s);   /* + assign_counts */ | IC-03
    src/vm_jit.c:        ic->starting_env = start; | IC-03
    src/vm_jit.c:        ic->starting_ver = start->binding_version; | IC-03
    src/vm_jit.c:        ic->target_ver   = start->binding_version; | IC-03
    src/vm_jit.c:        ic->slot_idx     = slot_idx; | IC-03
    src/vm_jit.c:        ic->walk_depth   = 0; | IC-03
    src/vm_jit.c:    if (__builtin_expect(!g_vm_multithreaded && ic->starting_env == target && | IC-04
    src/vm_jit.c:                         ic->starting_ver == target->binding_version && | IC-04
    src/vm_jit.c:                         ic->walk_depth == 0 && | IC-04
    src/vm_jit.c:                         ic->target_ver == target->binding_version, 1)) { | IC-04
    src/vm_jit.c:        vm_store_cached_slot(target, ic->slot_idx, s);   /* + assign_counts */ | IC-04
    src/vm_jit.c:        ic->starting_env = target; | IC-04
    src/vm_jit.c:        ic->starting_ver = target->binding_version; | IC-04
    src/vm_jit.c:        ic->target_ver   = target->binding_version; | IC-04
    src/vm_jit.c:        ic->slot_idx     = slot_idx; | IC-04
    src/vm_jit.c:        ic->walk_depth   = 0; | IC-04
    src/jit.c:    w = emit_and_imm32_eax(w, EIGS_NARROW(uint32_t, g_layout.dcache_mask)); | IC-27,IC-28
    src/jit.c:    w = emit_lea_rsi_rax_to_rsi(w, EIGS_NARROW(int32_t, g_layout.g_dict_cache_tpoff)); | IC-27,IC-28
    src/jit.c:        w = emit_cmp_rdi_disp32_rsi(w, g_layout.off_dcache_dict); | IC-27,IC-28
    src/jit.c:        w = emit_cmpl_imm32_disp32_rsi(w, g_layout.off_dcache_hash, h); | IC-27,IC-28
    src/jit.c:        w = emit_cmp_rdi_disp32_rsi(w, g_layout.off_dcache_dict); | IC-27,IC-28
    src/jit.c:        w = emit_cmpl_imm32_disp32_rsi(w, g_layout.off_dcache_hash, h); | IC-27,IC-28
    src/jit.c:    w = emit_mov_disp32_rsi_to_edx(w, g_layout.off_dcache_index); | IC-27,IC-28
    src/jit.c:    w = emit_u32(w, EIGS_NARROW(uint32_t, offsetof(EnvIC, slot_idx))); | IC-09,IC-10,IC-11,IC-12
    src/jit.c:            w = emit_cmp_rdx_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, starting_env))); | IC-09
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, starting_ver))); | IC-09
    src/jit.c:            w = emit_cmpb_imm8_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, walk_depth)), 0); | IC-09
    src/jit.c:            w = emit_cmpb_imm8_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, walk_depth)), 2); | IC-09
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, parent_ver))); | IC-09
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, target_ver))); | IC-09
    src/jit.c:            w = emit_mov_disp32_rax_to_esi(w, EIGS_NARROW(int32_t, offsetof(EnvIC, slot_idx))); | IC-09
    src/jit.c:            w = emit_cmp_rdx_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, starting_env))); | IC-10,IC-11,IC-12
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, starting_ver))); | IC-10,IC-11,IC-12
    src/jit.c:                w = emit_cmpb_imm8_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, walk_depth)), 2); | IC-10
    src/jit.c:                w = emit_cmpb_imm8_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, walk_depth)), 0); | IC-10,IC-11,IC-12
    src/jit.c:                w = emit_cmpb_imm8_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, walk_depth)), 0); | IC-10,IC-11,IC-12
    src/jit.c:            w = emit_cmp_rsi_disp32_rax(w, EIGS_NARROW(int32_t, offsetof(EnvIC, target_ver))); | IC-10,IC-11,IC-12
    src/jit.c:            w = emit_mov_disp32_rax_to_r9d(w, EIGS_NARROW(int32_t, offsetof(EnvIC, slot_idx))); | IC-10,IC-11,IC-12
    src/jit.c:            int inline_hit = g_layout.sizeof_dcache_entry == 16 && g_layout.dcache_ways == 2; | IC-27,IC-28
<!-- IC-POPULATION-END -->
