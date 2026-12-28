/* Runtime implementation of the IMPORT opcode. */
#include "module_loader.h"
#include "int_narrow.h"
#include "fsutil.h"
#include "trace.h"
#include "vm.h"

#if !EIGENSCRIPT_FREESTANDING
/* #821: import-collision diagnostic dedup — one warning per module name
 * per process (an import statement re-resolves on every execution, and a
 * collided name imported from several files would otherwise repeat the
 * same line). Process-lifetime by design: still-reachable at exit, which
 * LeakSanitizer does not report. HTTP code routes can import concurrently,
 * so the process-wide cache is protected across lookup, growth and insert. */
static int import_collision_first_report(const char *name) {
    static char **warned = NULL;
    static size_t warned_n = 0, warned_cap = 0;
    static pthread_mutex_t warned_lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&warned_lock);
    for (size_t i = 0; i < warned_n; i++) {
        if (strcmp(warned[i], name) == 0) {
            pthread_mutex_unlock(&warned_lock);
            return 0;
        }
    }
    /* A replay prints the taped warning and keeps no list. */
    if (warned_n == warned_cap) {
        warned_cap = warned_cap ? warned_cap * 2 : 8;
        warned = eigs_tape_resize(warned, warned_cap * sizeof(char *));
    }
    size_t bytes = strlen(name) + 1;
    warned[warned_n++] = memcpy(eigs_tape_resize(NULL, bytes), name, bytes);
    pthread_mutex_unlock(&warned_lock);
    return 1;
}
#endif

/* Consume source on every path, and end the caller's source unit before the
 * module runs. The module key and name are borrowed. */
static Value *execute_import(const char *name, int current_line,
                             const char *abs_path, char *source, int *unit) {
    /* #496: circular-import guard. `abs_path` is a confirmed cache
     * miss here (source acquisition returns early on a hit), so if
     * it is already on the in-flight load stack this import re-enters
     * a module whose load hasn't finished — a cycle that would
     * otherwise recurse to a C-stack SIGSEGV. Raise a catchable error
     * instead. The enter/leave brackets vm_execute below, where any
     * nested import runs. */
    if (eigs_loading_active(abs_path)) {
        free(source);
        rt_error(EK_IO, current_line,
            "import: circular dependency — '%s' is already being loaded",
            name);
        return make_null();
    }

    /* #1388/#2180: under the sealed builtin layer, not the importer's
     * globals. A builtin name means the builtin unless the MODULE rebinds
     * it; every other name must be local or explicitly imported. */
    Env *mod_env = env_new(g_builtin_env);
    int saved_errors = g_parse_errors;
    g_parse_errors = 0;
    EigsStderrSilence parse_guard;
    eigs_json_parse_silence_begin(&parse_guard);
    eigs_current->compile_heap_stop = 0;
    TokenList tl = tokenize(source);
    ASTNode *ast = parse(&tl);
    eigs_json_parse_silence_end(&parse_guard);
    if (g_parse_errors > 0) {
        g_parse_errors = saved_errors;
        free_ast(ast);  /* partial tree from the failed module parse (cf. #214) */
        free_tokenlist(&tl);
        free(source);
        env_decref(mod_env);
        if (eigs_current->compile_heap_stop) vm_heap_compile_refused();
        else rt_error(EK_PARSE, current_line, "import: parse errors in '%s'", name);
        return make_null();
    }
    /* Compile-stage diagnostics gate below (#337) — the counter stays
     * zeroed through compile_ast, mirroring eval/load_file. */

    /* A cached module can outlive the importing worker's intern table. */
    mod_env->module_name = xstrdup(name);

    /* Anchor nested imports at this module's directory. dirname()
     * derived from the canonicalized abs_path so the per-module
     * resolve dir survives symlinks and `..` segments. */
    char saved_resolve_dir[sizeof(g_import_resolve_dir)];
    memcpy(saved_resolve_dir, g_import_resolve_dir, sizeof(saved_resolve_dir));
    const char *last_slash = strrchr(abs_path, '/');
    if (last_slash && last_slash != abs_path) {
        size_t dlen = EIGS_NARROW(size_t, last_slash - abs_path);
        if (dlen >= sizeof(g_import_resolve_dir))
            dlen = sizeof(g_import_resolve_dir) - 1;
        memcpy(g_import_resolve_dir, abs_path, dlen);
        g_import_resolve_dir[dlen] = '\0';
    } else if (last_slash == abs_path) {
        g_import_resolve_dir[0] = '/';
        g_import_resolve_dir[1] = '\0';
    } else {
        g_import_resolve_dir[0] = '\0';
    }

    int saved_boundary = g_compile_module_boundary;
    g_compile_module_boundary = 1;                   /* #373 */
    /* #589: this module's own top-level statements compile here too.
     * Mark it so a bare top-level `name is expr` binds/updates only
     * within mod_env and never walks through to the importer's
     * global — load_file does NOT set this (its documented contract
     * keeps top-level writes in the caller's current scope). */
    int saved_import_toplevel = g_compile_import_toplevel;
    g_compile_import_toplevel = 1;
    /* #1046: the observer gate may have CLOSED on evidence gathered when
     * the importing unit was compiled -- its eager pass resolved this
     * literal import through the same resolver and scanned the module
     * then. The module scanned and the module compiled now are two reads
     * with the whole program in between; see builtin_load_file for the
     * two shapes (rewrite, shadow) and for why the predicate is the
     * module's OWN verdict against the sticky history-gap flag rather
     * than a one-shot bit transition. ACQUIRE pairs with
     * eigs_obs_enable's store order. */
    int obs_before_module = obs_flag_load_acquire(obs_needed);
    EigsChunk *mod_chunk = compile_ast(ast, mod_env, source, abs_path);
    g_compile_module_boundary = saved_boundary;
    g_compile_import_toplevel = saved_import_toplevel;
    /* The override belongs to compilation, not module execution. Runtime
     * eval must inherit its executing function's retained source directory,
     * even when that function is called by this imported module. */
    memcpy(g_import_resolve_dir, saved_resolve_dir, sizeof(saved_resolve_dir));
    /* As in eval: the chunk owns all it needs. */
    free_ast(ast);
    free_tokenlist(&tl);
    free(source);
    int history_missing = mod_chunk && chunk_reads_observer(mod_chunk) &&
        (!obs_before_module || g_obs_history_gap);
    if (!history_missing) vm_heap_unit_publish(unit, 1);
    if (eigs_current->compile_heap_stop) {
        g_parse_errors = saved_errors;
        chunk_free(mod_chunk);
        env_decref(mod_env);
        vm_heap_compile_refused();
        return make_null();
    }
    if (history_missing) {
        obs_flag_store(obs_history_gap, 1);
        g_parse_errors = saved_errors;
        chunk_free(mod_chunk);
        env_decref(mod_env);
        rt_error(EK_IO, current_line,
            "import: '%s' reads observer state, but the observer gate was "
            "closed when this program's earlier assignments ran — they have no "
            "recorded history, so an observer query about them would answer a "
            "rest value rather than the truth. Re-run with EIGS_OBS_FORCE=1.",
            name);
        return make_null();
    }
    if (g_parse_errors > 0) {
        g_parse_errors = saved_errors;
        chunk_free(mod_chunk);
        env_decref(mod_env);
        rt_error(EK_PARSE, current_line, "import: compile errors in '%s'", name);
        return make_null();
    }
    g_parse_errors = saved_errors;
    eigs_loading_enter(abs_path);            /* #496 */
    Value *mod_result = vm_execute(mod_chunk, mod_env);
    eigs_loading_leave(abs_path);            /* #496 */
    if (mod_result) val_decref(mod_result);
    chunk_free(mod_chunk);   /* creator ref; module fns hold their own */

    /* A runtime error leaves only a partial module environment. Let the
     * caller catch it and retry later without publishing that environment. */
    if (g_has_error) {
        env_decref(mod_env);
        return make_null();
    }

    /* Export public bindings from the executed module. */
    Value *mod_dict = make_dict(mod_env->count);
    for (int mi = 0; mi < mod_env->count; mi++) {
        if (!mod_env->names[mi] || mod_env->names[mi][0] == '_') continue;
        Value *mv = slot_to_value(mod_env->values[mi]);
        dict_set(mod_dict, mod_env->names[mi], mv);
        val_decref(mv);
    }
    /* Cache before dropping the creator ref — the cache takes its
     * own ref on both dict and env, so the module env stays alive
     * (a fn-free module would otherwise be reclaimed immediately,
     * which is fine, but caching the env keeps observer-trace
     * identity stable across re-imports). */
    /* #1057: the dict is a LIVE VIEW of mod_env, not a snapshot —
     * `M.x` reads the module's current binding and `M.x is v` writes
     * it. attach takes an owning ref on mod_env. */
    eigs_module_ns_attach(mod_dict, mod_env);
    if (!eigs_module_cache_put(abs_path, mod_dict, mod_env)) {
        /* The first publication owns this key until state teardown. Adopt its
         * namespace, releasing the private namespace and its env edge. */
        Value *winner = NULL;
        eigs_module_cache_get(abs_path, &winner);   /* owned ref */
        val_decref(mod_dict);
        mod_dict = winner;
    }
    env_decref(mod_env);
    return mod_dict;
}

Value *eigs_import_module(const char *name, int current_line) {
    /* Sandbox capability gate. builtin_sandbox_run's allowlist filters
     * NAMES in the environment; `import` is an OPCODE, so it bypassed the
     * allowlist entirely — a sandboxed chunk could emit OP_IMPORT, read any
     * .eigs file on the box (the request is "lib/%s.eigs" with no
     * validation, so `../../` traverses out of the script tree) and run its
     * body with the FULL builtin set, then call the returned module dict's
     * functions with the same reach. The name gate and the opcode gate have
     * to move together: any future opcode that touches the outside world
     * needs this check too. */
    if (g_sandbox_active) {
        rt_error(EK_SANDBOX, current_line,
                 "import '%s' blocked in sandbox", name);
        return make_null();
    }

    /* Source acquisition. The embedder's source provider
     * (eigs_set_source_provider) is consulted FIRST in every
     * profile; the filesystem chain is the hosted fallback and does
     * not exist in the freestanding profile (there the provider —
     * e.g. EigenOS's ROM bundle — is the only module source). */
    char abs_path[8192];         /* module-cache key */
    char *source = NULL;
    long source_size = 0;
    char *tape_identity = NULL;
    char *tape_error = NULL;
    char import_warning[4096] = "";
    EIGS_HEAP_SOURCE_UNIT(unit);
    eigs_heap_unit_read_begin(unit);

    Value *warning = NULL;
    if (g_replay_enabled) {
        int warning_taken = trace_replay_take("import_warning", &warning);
        if (!warning_taken) {
            rt_error(EK_IO, current_line,
                     "import_warning: recorded result is not replayable");
            return make_null();
        }
        if (warning && warning->type == VAL_STR && warning->data.str[0])
            fputs(warning->data.str, stderr);
    }
    val_decref(warning);
    int replay_source = trace_source_replay("import_source", &source, &source_size,
                                             &tape_identity, &tape_error);
    if (replay_source < 0) {
        return make_null();
    }
    if (replay_source > 0) {
        if (tape_error) {
            rt_error(EK_IO, current_line, "%s", tape_error);
            free(tape_error);
            return make_null();
        }
        snprintf(abs_path, sizeof abs_path, "%s", tape_identity);
        free(tape_identity);
    }

    const char *provided = source ? NULL : eigs_source_lookup(name);
    if (!source && eigs_current->heap_hard_crossed) {
        /* #3182: the provider passed the hard bound. Refuse the import here,
         * where the tape has a record, and not at the next dispatch: a replay
         * does not ask the provider. */
        if (__builtin_expect(g_trace_enabled, 0))
            trace_nondet_string("import_warning", "");
        vm_heap_refuse_text("import_source");
        return make_null();
    }
    if (provided) {
        /* Copy immediately: downstream owns + frees `source`, and
         * the provider's pointer is only guaranteed for this call.
         * Cache key uses a NUL-adjacent prefix no real path can
         * start with, so provider modules can't collide with files. */
        snprintf(abs_path, sizeof(abs_path), "\x01provider:%.1024s", name);
        Value *provider_cached = NULL;
        if (eigs_module_cache_get(abs_path, &provider_cached)) {
            if (__builtin_expect(g_trace_enabled, 0)) {
                trace_nondet_string("import_warning", "");
                trace_source_record("import_source", "", 0, abs_path, NULL);
            }
            return provider_cached;
        }
        if (vm_heap_text_past_stop(strlen(provided) + 1)) {
            if (__builtin_expect(g_trace_enabled, 0))
                trace_nondet_string("import_warning", "");
            vm_heap_refuse_text("import_source");
            return make_null();
        }
        source = xstrdup(provided);
        source_size = EIGS_NARROW(long, strlen(source));
    }
#if EIGENSCRIPT_FREESTANDING
    if (!source) {
        /* Raise with the real cause: there is no filesystem here,
         * and the registered provider (if any) had no entry. */
        char message[1400];
        snprintf(message, sizeof message,
            "import: module '%s' not found — no filesystem in the "
            "freestanding profile (no source-provider entry)", name);
        if (__builtin_expect(g_trace_enabled, 0)) {
            trace_nondet_string("import_warning", "");
        }
        trace_source_record("import_source", NULL, 0, NULL, message);
        rt_error(EK_IO, current_line, "%s", message);
        return make_null();
    }
#else
    if (!source) {
        char request[4096];
        char path_buf[8192];
        char shadowed[8192];

        /* #1056: functions retain their containing file's directory
         * even when called after the importing/loading frame returns. */
        const char *resolve_base = eigs_current_file_dir();

        /* #821: PROJECT-FIRST resolution, #904: a stdlib-root hit on the
         * bare request is the stdlib arm. Both live in eigs_import_resolve
         * (#1046) -- the ONE resolver, shared with the observer gate's
         * compile-time pass in compiler.c, so the module the gate scanned
         * before line 1 ran is the module compiled here. Resolving inline
         * in this handler is what kept #915's import half open: a second
         * copy would drift (#737). Do not re-inline it. */
        int resolved = eigs_import_resolve(resolve_base, name, path_buf, sizeof(path_buf),
                                           shadowed, sizeof(shadowed));
        char *resolution_error = NULL;
        if (!resolved) {
            snprintf(request, sizeof(request), "%.1024s.eigs and lib/%.1024s.eigs", name, name);
            resolution_error = eigs_file_resolve_message("import", resolve_base, request);
        } else if (resolved == EIGS_RESOLVE_PACKAGE) {
            /* The walk returned .../eigs_modules/<leaf>/<leaf>.eigs.
             * Check beside that entry BEFORE realpath or a cache hit:
             * it can be a symlink to a file already loaded by another name.
             * A refusal is taped like any other source acquisition error. */
            size_t dir_len = EIGS_NARROW(size_t, (strrchr(path_buf, '/') - path_buf)) + 1;
            char *manifest = xmalloc(dir_len + sizeof "eigs.json");
            memcpy(manifest, path_buf, dir_len);
            memcpy(manifest + dir_len, "eigs.json", sizeof "eigs.json");
            resolution_error = eigs_package_requirements_error(name, manifest);
            if (eigs_current->compile_heap_stop) {
                /* #3182: too large beside released values, perhaps. Reclaim
                 * them, as for a module's text, and try once more. */
                free(resolution_error);
                vm_heap_exceeds_after_collect(0, 1);
                resolution_error = eigs_package_requirements_error(name, manifest);
            }
            free(manifest);
            if (eigs_current->compile_heap_stop) {
                free(resolution_error);
                if (__builtin_expect(g_trace_enabled, 0))
                    trace_nondet_string("import_warning", "");
                vm_heap_refuse_text("import_source");
                return make_null();
            }
        }
        if (resolution_error) {
            if (__builtin_expect(g_trace_enabled, 0)) {
                trace_nondet_string("import_warning", "");
            }
            trace_source_record("import_source", NULL, 0, NULL, resolution_error);
            rt_error(EK_IO, current_line, "%s", resolution_error);
            free(resolution_error);
            return make_null();
        }
        if (shadowed[0] && import_collision_first_report(name)) {
            char ureal[8192];
            if (!realpath(path_buf, ureal))
                snprintf(ureal, sizeof(ureal), "%s", path_buf);
            snprintf(import_warning, sizeof import_warning,
                    "Warning: import '%.1024s' matches both a "
                    "project file and a stdlib module — using '%.1024s', "
                    "shadowing '%.1024s' (project-first; rename the file "
                    "to use the stdlib module)\n",
                    name, ureal, shadowed);
            fputs(import_warning, stderr);
        }

        /* The resolver has supplied the stable cache identity; consult it
         * before opening the module.  A cached module remains usable even
         * if its backing file was removed or replaced by a directory. */
        if (!realpath(path_buf, abs_path))
            snprintf(abs_path, sizeof(abs_path), "%s", path_buf);
        Value *early_cached = NULL;
        if (eigs_module_cache_get(abs_path, &early_cached)) {
            if (__builtin_expect(g_trace_enabled, 0)) {
                trace_nondet_string("import_warning", import_warning);
                trace_source_record("import_source", "", 0, abs_path, NULL);
            }
            return early_cached;
        }

        /* Module cache: canonicalize to absolute path so two different
         * importers (different cwds, different relative paths) hash to
         * the same entry. A hit projects the same module bindings through
         * a namespace dictionary owned by the importing thread. */
        if (!realpath(path_buf, abs_path)) {
            /* realpath shouldn't fail here (we just resolved + access'd
             * the file) but fall back to the resolved path so the cache
             * still functions when it does. */
            snprintf(abs_path, sizeof(abs_path), "%s", path_buf);
        }
        if (eigs_heap_capped() && vm_heap_text_past_stop(source_file_bytes(path_buf))) {
            if (__builtin_expect(g_trace_enabled, 0))
                trace_nondet_string("import_warning", import_warning);
            vm_heap_refuse_text("import_source");
            return make_null();
        }
        source = read_file_util(path_buf, &source_size);
        if (!source) {
            char message[1400];
            snprintf(message, sizeof message, "import: cannot read '%s'", name);
            if (__builtin_expect(g_trace_enabled, 0)) {
                trace_nondet_string("import_warning", import_warning);
            }
            trace_source_record("import_source", NULL, 0, NULL, message);
            rt_error(EK_IO, current_line, "%s", message);
            return make_null();
        }
    }
#endif /* !EIGENSCRIPT_FREESTANDING */

    if (!g_replay_enabled) {
        if (__builtin_expect(g_trace_enabled, 0)) {
            trace_nondet_string("import_warning", import_warning);
        }
        if (!trace_source_record("import_source", source,
                                 EIGS_NARROW(size_t, source_size), abs_path, NULL)) {
            free(source);
            return make_null();
        }
    }
    Value *cached_dict = NULL;
    if (eigs_module_cache_get(abs_path, &cached_dict)) {
        free(source);
        return cached_dict;
    }
    eigs_heap_unit_read_end(unit, EIGS_NARROW(size_t, source_size));

    return execute_import(name, current_line, abs_path, source, &unit);
}
