# Serialize every make that can write this tree (#1940). Two makes in one tree
# race on build/ and the src/eigenscript alias: R1.6e's suite saw its binary
# relinked mid-run, and sync #7's stop-gate build collided with a background
# build. tools/tree_lock.sh holds a tree-root lock (not in build/, which `make
# clean` removes) until this make exits. Recursive makes inherit the flag and
# skip it; so does a make that restarted itself after remaking an included
# makefile (same PID, lock already held). Without flock(1), nothing changes.
ifeq ($(strip $(EIGS_TREE_LOCK_HELD))$(MAKE_RESTARTS),)
EIGS_TREE_ROOT := $(patsubst %/,%,$(dir $(abspath $(lastword $(MAKEFILE_LIST)))))
EIGS_TREE_LOCK := $(shell sh '$(EIGS_TREE_ROOT)/tools/tree_lock.sh' '$(EIGS_TREE_ROOT)' $$PPID)
endif
export EIGS_TREE_LOCK_HELD := 1

VERSION := $(shell cat VERSION)
CC      := gcc
override WERROR_FLAGS := $(shell cat tools/werror_flags.txt)
ifeq ($(strip $(WERROR_FLAGS)),)
$(error missing, unreadable or empty tools/werror_flags.txt)
endif
# -Werror=implicit-function-declaration: an implicitly-declared function is
# assumed to return int, so on 64-bit a pointer-returning libc/GNU function
# (e.g. strcasestr without _GNU_SOURCE) has its return truncated to 32 bits —
# a corrupted pointer that segfaults at runtime, layout-dependently (this hid
# a remote-DoS in ext_http through CI; see #239). Make the whole class a hard
# build error instead of an ignorable warning.
CFLAGS  := -Wall -Wextra -Werror=implicit-function-declaration $(WERROR_FLAGS) -O2 -fstack-protector-strong -D_FORTIFY_SOURCE=2 -fPIE

# RELRO/BIND_NOW are ELF concepts; macOS's ld64 rejects -z, and PIE is
# already the default there. Without this split every Makefile link target
# (notably `make lsp`) fails on macOS even though build.sh works.
UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
LDFLAGS := -lm -lpthread
else
LDFLAGS := -pie -Wl,-z,relro,-z,now -lm -lpthread
endif

SRC_DIR := src
SOURCES := $(SRC_DIR)/eigenscript.c $(SRC_DIR)/float_int.c $(SRC_DIR)/lexer.c $(SRC_DIR)/parser.c $(SRC_DIR)/builtins.c $(SRC_DIR)/builtins_int.c $(SRC_DIR)/builtins_buf.c $(SRC_DIR)/builtins_host.c $(SRC_DIR)/builtins_tensor.c $(SRC_DIR)/fsutil.c $(SRC_DIR)/module_loader.c $(SRC_DIR)/package.c $(SRC_DIR)/hash.c $(SRC_DIR)/alloc.c $(SRC_DIR)/state.c $(SRC_DIR)/strbuf.c $(SRC_DIR)/ext_store.c $(SRC_DIR)/fmt.c $(SRC_DIR)/lint.c $(SRC_DIR)/lint_host.c $(SRC_DIR)/chunk.c $(SRC_DIR)/compiler.c $(SRC_DIR)/vm.c $(SRC_DIR)/vm_jit.c $(SRC_DIR)/observer_dump.c $(SRC_DIR)/task.c $(SRC_DIR)/jit.c $(SRC_DIR)/jit_checked.c $(SRC_DIR)/trace.c $(SRC_DIR)/eigs_embed.c $(SRC_DIR)/repl.c $(SRC_DIR)/step.c $(SRC_DIR)/tape_read.c $(SRC_DIR)/bundle.c $(SRC_DIR)/main.c
HOSTED_SOURCES := $(SOURCES) $(SRC_DIR)/ext_gfx.c
BINARY  := $(SRC_DIR)/eigenscript

# CLI-only translation units: linked into the binary, never into the
# runtime library (repl.c pulls termios/isatty — banned in the
# freestanding/embed profile, same footing as main.c; step.c is the
# --step tape-stepper, stdio+isatty, same footing).
CLI_ONLY := $(SRC_DIR)/main.c $(SRC_DIR)/repl.c $(SRC_DIR)/step.c $(SRC_DIR)/tape_read.c $(SRC_DIR)/bundle.c

# llhttp v9.4.4, vendored unchanged (#2370): compiled in exactly the builds that
# compile ext_http.c. Its objects get -Wno-unused-parameter (the generated
# parser has unused callback parameters; those files are never edited).
LLHTTP_SOURCES := $(SRC_DIR)/vendor/llhttp/llhttp.c $(SRC_DIR)/vendor/llhttp/api.c $(SRC_DIR)/vendor/llhttp/http.c
SERVER_SOURCES := $(HOSTED_SOURCES) $(SRC_DIR)/ext_http.c $(SRC_DIR)/ext_net.c $(LLHTTP_SOURCES)
SERVER_DB_SOURCES := $(SERVER_SOURCES) $(SRC_DIR)/ext_db.c

PREFIX  := $(HOME)/.local

# The LSP links the whole runtime (minus main.c): eigenscript.c calls into
# the VM/compiler/trace layers, so a hand-picked subset bitrots every time
# the runtime grows (it had, silently — nothing built this target in CI).
LSP_SOURCES := $(SRC_DIR)/eigenlsp.c $(filter-out $(CLI_ONLY),$(SOURCES))
LSP_BINARY  := $(SRC_DIR)/eigenlsp
# The sanitizer LSP links against one ASan runtime variant's objects (#2277).
# Default `asan`; CI's ASan shards pass `asan-server`, the variant they have
# already built, so the LSP step reuses those objects instead of compiling a
# second sanitizer variant. Only ASan variants are accepted: anything else
# would produce an uninstrumented "sanitizer" LSP.
LSP_ASAN_VARIANT ?= asan
LSP_ASAN_VARIANTS_OK := asan asan-server
LSP_ASAN_BINARY := build/$(LSP_ASAN_VARIANT)/lsp/eigenlsp

# The DAP server (#539 v3): the tape model TU plus the runtime it needs
# (observer_slot classification, trace_name_is_internal). Same link
# shape as the LSP — the whole runtime minus the CLI-only units, so it
# cannot bitrot against a hand-picked subset.
DAP_SOURCES := $(SRC_DIR)/eigsdap.c $(SRC_DIR)/tape_read.c $(filter-out $(CLI_ONLY),$(SOURCES))
DAP_BINARY  := $(SRC_DIR)/eigsdap

# Aux binaries that ALREADY exist on disk are version-checked by `make`/
# `make test` and relinked on skew (#825): after a VERSION bump a stale
# eigsdap records/reads tapes under the old version string and the #411
# gate correctly refuses them — reported as 18 unexplained DAP behavioral
# failures on every release cut. The refresh triggers ONLY on version
# skew (`--version` vs VERSION; a pre-#825 binary prints nothing and so
# also refreshes) — NOT on source drift, which would make every dev-loop
# `make` refresh auxiliary targets; an explicit `make dap`/`make lsp`
# tracks full source/header staleness via the real file targets below.
# Fresh checkouts (CI) have no aux binaries and build nothing extra.
AUX_PRESENT := $(wildcard $(LSP_BINARY) $(DAP_BINARY))
define AUX_REFRESH
	@for b in $(AUX_PRESENT); do \
		v="$$($$b --version </dev/null 2>/dev/null)"; \
		if [ "$$v" != "$(VERSION)" ]; then \
			echo "refreshing $$b ($${v:-pre-#825} -> $(VERSION))"; \
			case $$b in \
				*eigsdap) $(MAKE) --no-print-directory dap ;; \
				*eigenlsp) $(MAKE) --no-print-directory lsp ;; \
			esac; \
		fi; \
	done
endef

.PHONY: db-params-test all build server server-db zlib lib amalgamation tsan test test-changed precheck sandbox-intern-test install clean coverage coverage-clean fuzz fuzz-run fuzz-pool-off fuzz-targets fuzz-libfuzzer-pool-off fuzz-libfuzzer-targets lsp lsp-asan dap jit-smoke embed-smoke embed-smoke-asan embed-smoke-asan-server embed-smoke-gfx embed-concurrent asan asan-server valgrind pgo poison freestanding-check freestanding-libc-diff tsan-server nativefn-test arming-mt-test embed-roads print-% sigpipe-contract-test ui-sdl-input-gfx gfx-x11-regressions pool-off asan-pool-off pool-off-num pool-off-callenv asan-pool-off-num asan-pool-off-callenv jit-checked jit-checked-plant ichit smi-trap fsync-test-hooks underarity-hooks

# ---- Per-variant objdir engine (#740) -------------------------------------
# The engine's rules are defined before `all`, so pin the default goal.
.DEFAULT_GOAL := all
# Every runtime variant compiles into its own build/<variant>/ objdir with
# -MMD/-MP header-dependency tracking, links build/<variant>/eigenscript,
# and the phony target re-points src/eigenscript at it (hard link — see
# RELINK below for why not a symlink). So: variants COEXIST (make asan no
# longer destroys the release binary — and switching back is an instant
# relink, not a 22-TU rebuild), and rebuilds within a variant are
# incremental. The alias keeps every existing consumer of src/eigenscript
# working unchanged. The suite's fingerprint guard (#681) still applies:
# re-pointing the alias or relinking the same variant mid-suite is caught
# at the next section seam.
VERDEF   := -DEIGENSCRIPT_VERSION='"$(VERSION)"'
DEFS_OFF := -DEIGENSCRIPT_EXT_HTTP=0 -DEIGENSCRIPT_EXT_DB=0
# Check the trailing sentinel at the cached byte length in debug builds.
# Interior zero bytes are payload. Scanning from the start on every read
# would also make repeated offset searches quadratic under Valgrind.
STRLEN_CHECK := -DEIGS_STR_LEN_CHECK
ASAN_FLAGS := -fsanitize=address,undefined,float-cast-overflow $(WERROR_FLAGS) -g -O1 $(STRLEN_CHECK)

SRC_V_release := $(HOSTED_SOURCES)
FLAGS_release := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_release  := $(LDFLAGS) -ldl

SRC_V_server := $(SERVER_SOURCES)
FLAGS_server := $(CFLAGS) -DEIGENSCRIPT_EXT_HTTP=1 -DEIGENSCRIPT_EXT_DB=0 -DEIGENSCRIPT_EXT_NET=1 -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_server  := $(LDFLAGS) -ldl

SRC_V_server-db := $(SERVER_DB_SOURCES)
FLAGS_server-db := $(CFLAGS) -I/usr/include/postgresql -DEIGENSCRIPT_EXT_HTTP=1 -DEIGENSCRIPT_EXT_DB=1 -DEIGENSCRIPT_EXT_NET=1 -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_server-db  := $(LDFLAGS) -ldl -lpq

SRC_V_zlib := $(HOSTED_SOURCES)
FLAGS_zlib := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGENSCRIPT_EXT_ZLIB=1 $(VERDEF)
LIBS_zlib  := $(LDFLAGS) -ldl -lz

SRC_V_asan := $(HOSTED_SOURCES)
FLAGS_asan := $(ASAN_FLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_asan  := -lm -lpthread -ldl

SRC_V_asan-server := $(SERVER_SOURCES)
FLAGS_asan-server := $(ASAN_FLAGS) -DEIGENSCRIPT_EXT_HTTP=1 -DEIGENSCRIPT_EXT_DB=0 -DEIGENSCRIPT_EXT_NET=1 -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_asan-server  := -lm -lpthread -ldl

SRC_V_tsan := $(SOURCES)
FLAGS_tsan := -fsanitize=thread $(WERROR_FLAGS) -g -O1 -DEIGS_TSAN_TEST_SEAM $(DEFS_OFF) $(VERDEF)
LIBS_tsan  := -lm -lpthread

SRC_V_tsan-server := $(SERVER_SOURCES)
FLAGS_tsan-server := -fsanitize=thread $(WERROR_FLAGS) -g -O1 -DEIGS_TSAN_TEST_SEAM -DEIGENSCRIPT_EXT_HTTP=1 -DEIGENSCRIPT_EXT_DB=0 -DEIGENSCRIPT_EXT_NET=1 -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_tsan-server  := -lm -lpthread -ldl

SRC_V_valgrind := $(HOSTED_SOURCES)
FLAGS_valgrind := $(WERROR_FLAGS) -g -O1 -DEIGS_VALGRIND $(STRLEN_CHECK) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_valgrind  := -lm -lpthread -ldl

SRC_V_poison := $(HOSTED_SOURCES)
FLAGS_poison := $(WERROR_FLAGS) -g -O1 -DEIGS_POISON $(STRLEN_CHECK) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 $(VERDEF)
LIBS_poison  := -lm -lpthread -ldl

# #1665 pool-off: release build with every recycling pool bypassed
# (-DEIGS_POOL_OFF). Same flags/libs as release otherwise, so a measurement
# against release isolates the pools alone. The default build is unchanged.
SRC_V_pool-off := $(HOSTED_SOURCES)
FLAGS_pool-off := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_POOL_OFF $(VERDEF)
LIBS_pool-off  := $(LDFLAGS) -ldl

# #1665 pool-off under ASan+UBSan: every Value/Env/string allocation is a real
# malloc/free, so ASan sees lifetimes the pools used to hide (the #1661 class).
SRC_V_asan-pool-off := $(HOSTED_SOURCES)
FLAGS_asan-pool-off := $(ASAN_FLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_POOL_OFF $(VERDEF)
LIBS_asan-pool-off  := -lm -lpthread -ldl

# #1665 remaining per-layer arms: each release-equivalent build bypasses EXACTLY
# ONE recycling pool, so a measurement against release prices that layer in
# isolation (the pre-registered per-layer decision rule). Two separate
# variants = two non-colliding build/<variant>/ objdirs; -DEIGS_POOL_OFF
# (both at once) stays the pool-off variant above. Same release flags/libs as
# pool-off otherwise.
SRC_V_pool-off-num := $(HOSTED_SOURCES)
FLAGS_pool-off-num := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_POOL_OFF_NUM $(VERDEF)
LIBS_pool-off-num  := $(LDFLAGS) -ldl

SRC_V_pool-off-callenv := $(HOSTED_SOURCES)
FLAGS_pool-off-callenv := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_POOL_OFF_CALLENV $(VERDEF)
LIBS_pool-off-callenv  := $(LDFLAGS) -ldl

# The same two arms under ASan+UBSan. Each turns exactly one pool off, so a
# stale read after reuse is a heap-use-after-free in that pool while the other
# pool stays on and keeps its park poisoning (suite sections [0fg], [0fgb]).
SRC_V_asan-pool-off-num := $(HOSTED_SOURCES)
FLAGS_asan-pool-off-num := $(ASAN_FLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_POOL_OFF_NUM $(VERDEF)
LIBS_asan-pool-off-num  := -lm -lpthread -ldl

SRC_V_asan-pool-off-callenv := $(HOSTED_SOURCES)
FLAGS_asan-pool-off-callenv := $(ASAN_FLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_POOL_OFF_CALLENV $(VERDEF)
LIBS_asan-pool-off-callenv  := -lm -lpthread -ldl

# #1665 follow-up: release build whose JIT emits a slot witness before every
# direct env-slot access (GET_LOCAL/SET_LOCAL/LOCAL_DOT_*, the inline EnvIC
# hit paths): a slot out of range of the env, or a stale cached values base,
# aborts with the read site (jit.h EIGS_JIT_CHECKED). The default emitter is
# unchanged. Check parameter names at frame push too, since a fresh
# slot can be in range even when the caller skipped its bind.
SRC_V_jit-checked := $(HOSTED_SOURCES)
FLAGS_jit-checked := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_JIT_CHECKED -DEIGS_SLOT_CHECKED $(VERDEF)
LIBS_jit-checked  := $(LDFLAGS) -ldl

# #1686: opt-in proof build.  The counter storage and emitted increments do
# not exist unless this dedicated variant is selected.
SRC_V_ichit := $(HOSTED_SOURCES)
FLAGS_ichit := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_IC_HITCOUNT $(VERDEF)
LIBS_ichit  := $(LDFLAGS) -ldl

# #1758: compatibility target for the pre-R1.3 int-source gate. R1.3 retires
# EIGS_SMI_TRAP now that integer literals are producers; slot_as_ptr still
# checks tags through EIGS_SLOT_CHECKED. Historical R1.1/R1.2 calibrations
# build their pinned pre-flip source rather than treating this as a trap.
SRC_V_smi-trap := $(HOSTED_SOURCES)
FLAGS_smi-trap := $(CFLAGS) $(DEFS_OFF) -DEIGENSCRIPT_EXT_GFX=1 -DEIGS_SMI_TRAP -DEIGS_SLOT_CHECKED $(VERDEF)
LIBS_smi-trap  := $(LDFLAGS) -ldl

# Exercise the real request loop with pipe barriers only in the test binary.
SRC_V_http-budget := $(SERVER_SOURCES)
FLAGS_http-budget := $(FLAGS_server) -DEIGS_HTTP_BUDGET_TEST
LIBS_http-budget := $(LIBS_server)

SRC_V_tsan-server-db := $(SERVER_DB_SOURCES)
FLAGS_tsan-server-db := $(filter-out -DEIGENSCRIPT_EXT_DB=0,$(FLAGS_tsan-server)) -DEIGENSCRIPT_EXT_DB=1 -I/usr/include/postgresql
LIBS_tsan-server-db := $(LIBS_tsan-server) -lpq

# Like the LSP, the fuzz harness links the whole runtime minus main.c —
# the old hand-picked subset bitrotted when the bytecode VM replaced the
# tree-walking evaluator (eval_node), leaving `make fuzz` unbuildable.
FUZZ_SOURCES := $(filter-out $(CLI_ONLY),$(SOURCES))
FUZZ_DEFS := -DEIGENSCRIPT_EXT_HTTP=0 -DEIGENSCRIPT_EXT_DB=0 -DEIGENSCRIPT_VERSION='"fuzz"' -DEIGS_POOL_OFF

# #2348: the same, with the HTTP server compiled in, for fuzz/fuzz_http.c.
# ext_http.c itself is left out: the harness includes it, to reach its
# static request reader.
SRC_V_fuzz-http-pool-off := $(FUZZ_SOURCES) $(LLHTTP_SOURCES)
FUZZ_HTTP_DEFS := $(filter-out -DEIGENSCRIPT_EXT_HTTP=0,$(FUZZ_DEFS)) -DEIGENSCRIPT_EXT_HTTP=1 -DEIGENSCRIPT_EXT_NET=0
FLAGS_fuzz-http-pool-off := -g -fsanitize=address,undefined $(WERROR_FLAGS) $(FUZZ_HTTP_DEFS)
LIBS_fuzz-http-pool-off := -lm -lpthread

# #2753: the runtime objects of the pool-off fuzz stdin targets (fuzz/,
# `make fuzz-pool-off`, `make fuzz-targets`). Never linked as a CLI: the
# targets link these objects with their own harness and no main.c.
SRC_V_fuzz-pool-off := $(FUZZ_SOURCES)
FLAGS_fuzz-pool-off := -g -fsanitize=address,undefined $(WERROR_FLAGS) $(FUZZ_DEFS)
LIBS_fuzz-pool-off := -lm -lpthread

VARIANTS := release server server-db http-budget tsan-server-db zlib asan asan-server tsan tsan-server valgrind poison pool-off asan-pool-off pool-off-num pool-off-callenv asan-pool-off-num asan-pool-off-callenv jit-checked ichit smi-trap fuzz-pool-off fuzz-http-pool-off

# Objects depend on Makefile+VERSION so a flag or version-string change
# rebuilds; header edits are covered by the generated .d files.
define VARIANT_RULES
OBJ_$(1) := $$(patsubst $(SRC_DIR)/%.c,build/$(1)/%.o,$$(SRC_V_$(1)))
build/$(1)/vendor/llhttp/%.o: $(SRC_DIR)/vendor/llhttp/%.c Makefile VERSION tools/werror_flags.txt | build/$(1)
	@mkdir -p $$(@D)
	$$(CC) $$(FLAGS_$(1)) -Wno-unused-parameter -MMD -MP -c $$< -o $$@
build/$(1)/%.o: $(SRC_DIR)/%.c Makefile VERSION tools/werror_flags.txt | build/$(1)
	$$(CC) $$(FLAGS_$(1)) -MMD -MP -c $$< -o $$@
build/$(1)/eigenscript: $$(OBJ_$(1))
	$$(CC) $$(FLAGS_$(1)) -o $$@ $$(OBJ_$(1)) $$(LIBS_$(1))
build/$(1):
	@mkdir -p $$@
-include $$(OBJ_$(1):.o=.d)
endef
$(foreach V,$(VARIANTS),$(eval $(call VARIANT_RULES,$(V))))

# The retarget lives in the phony targets below (not the link recipe) so
# `make <variant>` always points src/eigenscript at that variant, even
# when its binary was already up to date. HARD link, not symlink: the
# runtime resolves lib/ relative to /proc/self/exe, which dereferences a
# symlink to build/<variant>/ and would lose the executable-relative
# stdlib; a hard link keeps the exec'd path at src/eigenscript.
define RELINK
@ln -f build/$(1)/eigenscript $(BINARY)
endef

# Introspection helper: `make print-SOURCES` echoes a variable's value.
# tests/test_leak_guard.sh derives its ASan build source list from the
# canonical SOURCES via this target rather than hardcoding it (which drifted
# silently across the 0.15.0 multi-state refactor — see #223).
print-%:
	@echo '$($*)'

all: build
	$(AUX_REFRESH)

build: build/release/eigenscript
	$(call RELINK,release)
	@echo "EigenScript $(VERSION) built. Binary: $$(du -sh build/release/eigenscript | cut -f1)"

SLOT_TEST_VARIANT ?= release
SLOT_TEST_OBJ := $(filter-out build/$(SLOT_TEST_VARIANT)/main.o,$(OBJ_$(SLOT_TEST_VARIANT)))
build/$(SLOT_TEST_VARIANT)/test_container_slots: tests/test_container_slots.c $(SLOT_TEST_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(SLOT_TEST_VARIANT)) -I$(SRC_DIR) -o $@ $< $(SLOT_TEST_OBJ) $(LIBS_$(SLOT_TEST_VARIANT))
.PHONY: container-slot-test
container-slot-test: build/$(SLOT_TEST_VARIANT)/test_container_slots
	@echo "Container slot API test built: $<"

# #1758 R1.1: the C slot test (docs/design/phase2-numbers.md 2.5). It includes
# the single-file amalgamation so the static slot classifiers are reachable;
# tests/phase2/slot_layer.sh runs it and compares the entries it examined with
# the population tools/phase2_inventory.py derives. The release flavour turns
# on slot_as_ptr's refusal with -DEIGS_SLOT_CHECKED; ASan turns it on itself.
# Both carry -Wall -Wextra, and the runner fails on any GCC warning: release
# compiles the amalgamation at -O0 and ASan at -O1, the two levels #1775
# found warnings at (and -O0 is about 41 s against -O2's 162 s).
PHASE2_SLOT_VARIANT ?= release
PHASE2_SLOT_FLAGS_release := -Wall -Wextra $(WERROR_FLAGS) -O0 -g -DEIGS_SLOT_CHECKED
PHASE2_SLOT_FLAGS_asan := -Wall -Wextra $(ASAN_FLAGS)
# Keep line numbers for sanitizer reports. Tracking every local across the
# amalgamated VM dispatch graph dominates the build of this one test.
PHASE2_SLOT_DEBUG_asan := -g1
build/phase2/eigenscript_all.c: $(filter-out $(CLI_ONLY),$(SOURCES)) $(wildcard $(SRC_DIR)/*.h) tools/amalgamate.sh Makefile
	bash tools/amalgamate.sh build/phase2
build/phase2/slot_layer_%: tests/phase2/slot_layer.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) $(PHASE2_SLOT_DEBUG_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread
.PHONY: phase2-slot-test
phase2-slot-test: build/phase2/slot_layer_$(PHASE2_SLOT_VARIANT)
	@echo "phase2 slot test built: $<"

# #1758 R1.6a: final reader C fixture, through the no-SDL amalgamation.
PHASE2_READERS_VARIANT ?= release
PHASE2_READERS_FIXTURE ?= readers
build/phase2/readers_%: tests/phase2/readers.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread
# R1.6d-D1: raw stored payloads through the actual graphics/audio readers.
build/phase2/gfx_audio_boundary_%: tests/phase2/gfx_audio_boundary.c src/ext_gfx.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread -ldl
build/phase2/gfx_byte_boundary_%: tests/phase2/gfx_byte_boundary.c src/ext_gfx.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread -ldl
# R1.6z-D1 public getter bit-round-trip gate; compile outside timed MAP rows.
build/phase2/embed_buffer_get_raw_%: tests/phase2/embed_buffer_get_raw.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread
# Q7 lands in R1.6e; an absent source is a build failure once selected.
build/phase2/q7_readers_%: tests/phase2/q7_readers.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread
# N6: actual shared writer plus Python repr/bit/truncation oracle cases.
build/phase2/num_text_%: tests/phase2/num_text.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread
# R1.7-D4: signed-zero constant keys are compared by bits.
build/phase2/const_dedup_bits_%: tests/phase2/const_dedup_bits.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread
.PHONY: phase2-readers-test
phase2-readers-test: build/phase2/$(PHASE2_READERS_FIXTURE)_$(PHASE2_READERS_VARIANT)
	@echo "phase2 reader test built: $<"
# R2.2: non-clamping IEEE results, sticky math status and opt-in strict
# arithmetic use the real embed VM. Keep the historical target for suite
# variants; link their actual runtime/thread state, not duplicated helpers.
NUM_GUARD_VALUE_VARIANT ?= release
NUM_GUARD_VALUE_OBJ := $(filter-out build/$(NUM_GUARD_VALUE_VARIANT)/main.o,$(OBJ_$(NUM_GUARD_VALUE_VARIANT)))
build/$(NUM_GUARD_VALUE_VARIANT)/test_num_guard_value: tests/test_num_guard_value.c $(NUM_GUARD_VALUE_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(NUM_GUARD_VALUE_VARIANT)) -I$(SRC_DIR) -o $@ $< $(NUM_GUARD_VALUE_OBJ) $(LIBS_$(NUM_GUARD_VALUE_VARIANT))
.PHONY: num-guard-value-test
num-guard-value-test: build/$(NUM_GUARD_VALUE_VARIANT)/test_num_guard_value
	@echo "IEEE result/status test built: $<"

EMBED_STRICT_VARIANT ?= release
EMBED_STRICT_OBJ := $(filter-out build/$(EMBED_STRICT_VARIANT)/main.o,$(OBJ_$(EMBED_STRICT_VARIANT)))
build/$(EMBED_STRICT_VARIANT)/test_embed_strict_calls: tests/test_embed_strict_calls.c $(EMBED_STRICT_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(EMBED_STRICT_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_STRICT_OBJ) $(LIBS_$(EMBED_STRICT_VARIANT))
.PHONY: embed-strict-calls-test
embed-strict-calls-test: build/$(EMBED_STRICT_VARIANT)/test_embed_strict_calls
	@echo "embed strict calls test built: $<"

# R23-1: encoder failure-return is observable below the public VM error.
WRITER_JSON_VARIANT ?= release
WRITER_JSON_OBJ := $(filter-out build/$(WRITER_JSON_VARIANT)/main.o,$(OBJ_$(WRITER_JSON_VARIANT)))
build/$(WRITER_JSON_VARIANT)/test_writer_json: tests/phase2/writer_json.c $(WRITER_JSON_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(WRITER_JSON_VARIANT)) -I$(SRC_DIR) -o $@ $< $(WRITER_JSON_OBJ) $(LIBS_$(WRITER_JSON_VARIANT))
.PHONY: writer-json-test
writer-json-test: build/$(WRITER_JSON_VARIANT)/test_writer_json
	@echo "JSON writer failure test built: $<"

# Focused lifetime regression for sandbox descriptor interns (#964). Link the
# public embedding/runtime surface without CLI-only translation units so the
# C test can inspect the internal thread-local intern accounting directly.
SANDBOX_INTERN_TEST := build/release/test_sandbox_intern_lifetime
SANDBOX_INTERN_TEST_OBJ := build/release/test_sandbox_intern_lifetime.o
$(SANDBOX_INTERN_TEST_OBJ): tests/test_sandbox_intern_lifetime.c Makefile VERSION tools/werror_flags.txt $(wildcard $(SRC_DIR)/*.h) | build/release
	$(CC) $(FLAGS_release) -I$(SRC_DIR) -MMD -MP -c $< -o $@
$(SANDBOX_INTERN_TEST): $(SANDBOX_INTERN_TEST_OBJ) $(filter-out build/release/main.o build/release/repl.o build/release/step.o build/release/tape_read.o build/release/bundle.o,$(OBJ_release))
	$(CC) $(FLAGS_release) -o $@ $^ $(LIBS_release)
sandbox-intern-test: $(SANDBOX_INTERN_TEST)
	@echo "Sandbox intern lifetime test built: $(SANDBOX_INTERN_TEST)"

# #1403: direct exact-boundary/overflow controls for cumulative VM work.
SANDBOX_WORK_VARIANT ?= release
SANDBOX_WORK_TEST := build/$(SANDBOX_WORK_VARIANT)/test_sandbox_work_budget
SANDBOX_WORK_OBJ := $(filter-out build/$(SANDBOX_WORK_VARIANT)/main.o build/$(SANDBOX_WORK_VARIANT)/repl.o build/$(SANDBOX_WORK_VARIANT)/step.o build/$(SANDBOX_WORK_VARIANT)/tape_read.o build/$(SANDBOX_WORK_VARIANT)/bundle.o,$(OBJ_$(SANDBOX_WORK_VARIANT)))
$(SANDBOX_WORK_TEST): tests/test_sandbox_work_budget.c $(SANDBOX_WORK_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile VERSION tools/werror_flags.txt
	$(CC) $(FLAGS_$(SANDBOX_WORK_VARIANT)) -I$(SRC_DIR) -o $@ $< $(SANDBOX_WORK_OBJ) $(LIBS_$(SANDBOX_WORK_VARIANT))
.PHONY: sandbox-work-test
sandbox-work-test: $(SANDBOX_WORK_TEST)
	@echo "Sandbox work budget test built: $(SANDBOX_WORK_TEST)"

# #3182: the heap checks on one thread leave out what another thread's open
# source unit holds.
HEAP_UNITS_VARIANT ?= release
HEAP_UNITS_TEST := build/$(HEAP_UNITS_VARIANT)/test_heap_units
HEAP_UNITS_OBJ := $(filter-out build/$(HEAP_UNITS_VARIANT)/main.o,$(OBJ_$(HEAP_UNITS_VARIANT)))
$(HEAP_UNITS_TEST): tests/test_heap_units.c $(HEAP_UNITS_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile VERSION tools/werror_flags.txt
	$(CC) $(FLAGS_$(HEAP_UNITS_VARIANT)) -I$(SRC_DIR) -o $@ $< $(HEAP_UNITS_OBJ) $(LIBS_$(HEAP_UNITS_VARIANT))
.PHONY: heap-units-test
heap-units-test: $(HEAP_UNITS_TEST)
	@echo "Heap source unit test built: $(HEAP_UNITS_TEST)"

# What a sandbox run shares with the host functions that it calls.
SANDBOX_HOST_VARIANT ?= release
SANDBOX_HOST_TEST := build/$(SANDBOX_HOST_VARIANT)/test_sandbox_host
SANDBOX_HOST_OBJ := $(filter-out build/$(SANDBOX_HOST_VARIANT)/main.o,$(OBJ_$(SANDBOX_HOST_VARIANT)))
$(SANDBOX_HOST_TEST): tests/test_sandbox_host.c $(SANDBOX_HOST_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile VERSION tools/werror_flags.txt
	$(CC) $(FLAGS_$(SANDBOX_HOST_VARIANT)) -I$(SRC_DIR) -o $@ $< $(SANDBOX_HOST_OBJ) $(LIBS_$(SANDBOX_HOST_VARIANT))
.PHONY: sandbox-host-test
sandbox-host-test: $(SANDBOX_HOST_TEST)
	@echo "Sandbox host test built: $(SANDBOX_HOST_TEST)"

# #1082: a builtin's line-0 raise with no live VM frame reports the trace stamp
ERRLINE_TEST := build/release/test_error_line_fallback
ERRLINE_TEST_OBJ := build/release/test_error_line_fallback.o
$(ERRLINE_TEST_OBJ): tests/test_error_line_fallback.c Makefile VERSION tools/werror_flags.txt $(wildcard $(SRC_DIR)/*.h) | build/release
	$(CC) $(FLAGS_release) -I$(SRC_DIR) -MMD -MP -c $< -o $@
$(ERRLINE_TEST): $(ERRLINE_TEST_OBJ) $(filter-out build/release/main.o build/release/repl.o build/release/step.o build/release/tape_read.o build/release/bundle.o,$(OBJ_release))
	$(CC) $(FLAGS_release) -o $@ $^ $(LIBS_release)
errline-test: $(ERRLINE_TEST)
	@echo "Error-line fallback test built: $(ERRLINE_TEST)"

# #1060: a native function registered with a name reports as a user fn
# (`type of` -> "fn", printing -> `<fn NAME>`); C-level because only a linked
# runtime (the AOT) can make one.
NATIVEFN_TEST := build/release/test_native_fn
NATIVEFN_TEST_OBJ := build/release/test_native_fn.o
$(NATIVEFN_TEST_OBJ): tests/test_native_fn.c Makefile VERSION tools/werror_flags.txt $(wildcard $(SRC_DIR)/*.h) | build/release
	$(CC) $(FLAGS_release) -I$(SRC_DIR) -MMD -MP -c $< -o $@
$(NATIVEFN_TEST): $(NATIVEFN_TEST_OBJ) $(filter-out build/release/main.o build/release/repl.o build/release/step.o build/release/tape_read.o build/release/bundle.o,$(OBJ_release))
	$(CC) $(FLAGS_release) -o $@ $^ $(LIBS_release)
nativefn-test: $(NATIVEFN_TEST)
	@echo "Native-fn identity test built: $(NATIVEFN_TEST)"

# #1145(b): two EigsStates on two OS threads with no spawn — the shape where
# the per-STATE `multithreaded` flag is 0 on both sides and nothing widens the
# process-global observer arming sets. Same variant discipline as
# embed-observer-test: build against the variant the suite is running, and
# never repoint the CLI alias.
ARMING_MT_VARIANT ?= release
ARMING_MT_OBJ := $(filter-out build/$(ARMING_MT_VARIANT)/main.o,$(OBJ_$(ARMING_MT_VARIANT)))
build/$(ARMING_MT_VARIANT)/test_arming_two_states: tests/test_arming_two_states.c $(ARMING_MT_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(ARMING_MT_VARIANT)) -I$(SRC_DIR) -o $@ $< $(ARMING_MT_OBJ) $(LIBS_$(ARMING_MT_VARIANT))
.PHONY: arming-mt-test
arming-mt-test: build/$(ARMING_MT_VARIANT)/test_arming_two_states
	@echo "Arming two-state test built: build/$(ARMING_MT_VARIANT)/test_arming_two_states"

# #1151/#1607: host signal dispositions survive the socket, net, exec_capture
# and HTTP entry points. Build against the selected runtime variant without
# repointing the CLI alias.
SIGPIPE_VARIANT ?= release
SIGPIPE_OBJ := $(filter-out build/$(SIGPIPE_VARIANT)/main.o,$(OBJ_$(SIGPIPE_VARIANT)))
build/$(SIGPIPE_VARIANT)/test_sigpipe_contract: tests/test_sigpipe_contract.c $(SIGPIPE_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(SIGPIPE_VARIANT)) -I$(SRC_DIR) -o $@ $< $(SIGPIPE_OBJ) $(LIBS_$(SIGPIPE_VARIANT))
sigpipe-contract-test: build/$(SIGPIPE_VARIANT)/test_sigpipe_contract
	@echo "SIGPIPE contract test built: $<"

# #1038/#1028: same runtime variant as the suite; never repoint the CLI alias.
EMBED_NAN_VARIANT ?= release
EMBED_NAN_OBJ := $(filter-out build/$(EMBED_NAN_VARIANT)/main.o,$(OBJ_$(EMBED_NAN_VARIANT)))
build/$(EMBED_NAN_VARIANT)/test_embed_nan: tests/phase2/embed_nan.c $(EMBED_NAN_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(EMBED_NAN_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_NAN_OBJ) $(LIBS_$(EMBED_NAN_VARIANT))
.PHONY: embed-nan-test
embed-nan-test: build/$(EMBED_NAN_VARIANT)/test_embed_nan
	build/$(EMBED_NAN_VARIANT)/test_embed_nan

EMBED_OBSERVER_VARIANT ?= release
EMBED_OBSERVER_OBJ := $(filter-out build/$(EMBED_OBSERVER_VARIANT)/main.o,$(OBJ_$(EMBED_OBSERVER_VARIANT)))
build/$(EMBED_OBSERVER_VARIANT)/test_embed_observer: tests/test_embed_observer.c $(EMBED_OBSERVER_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(EMBED_OBSERVER_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_OBSERVER_OBJ) $(LIBS_$(EMBED_OBSERVER_VARIANT))
.PHONY: embed-observer-test
embed-observer-test: build/$(EMBED_OBSERVER_VARIANT)/test_embed_observer
	@echo "Embed observer test built: $<"

build/$(EMBED_OBSERVER_VARIANT)/test_observer_growth: tests/test_observer_growth.c $(EMBED_OBSERVER_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(EMBED_OBSERVER_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_OBSERVER_OBJ) $(LIBS_$(EMBED_OBSERVER_VARIANT))
.PHONY: observer-growth-test
observer-growth-test: build/$(EMBED_OBSERVER_VARIANT)/test_observer_growth

# #1162: two host threads attach sequentially to one state. Use the same
# owning-variant compile/link recipe as the other embed API C contracts.
EMBED_MULTIATTACH_VARIANT ?= release
EMBED_MULTIATTACH_OBJ := $(filter-out build/$(EMBED_MULTIATTACH_VARIANT)/main.o,$(OBJ_$(EMBED_MULTIATTACH_VARIANT)))
build/$(EMBED_MULTIATTACH_VARIANT)/test_embed_multiattach: tests/test_embed_multiattach.c $(EMBED_MULTIATTACH_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(EMBED_MULTIATTACH_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_MULTIATTACH_OBJ) $(LIBS_$(EMBED_MULTIATTACH_VARIANT))
.PHONY: embed-multiattach-test
embed-multiattach-test: build/$(EMBED_MULTIATTACH_VARIANT)/test_embed_multiattach
	@echo "Embed multi-attach test built: $<"

# #2433: a public-API boxed integer spans the host's first and last program.
EMBED_INT_FREELIST_VARIANT ?= release
EMBED_INT_FREELIST_OBJ := $(filter-out build/$(EMBED_INT_FREELIST_VARIANT)/main.o,$(OBJ_$(EMBED_INT_FREELIST_VARIANT)))
build/$(EMBED_INT_FREELIST_VARIANT)/test_embed_integer_freelist: tests/test_embed_integer_freelist.c $(EMBED_INT_FREELIST_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(EMBED_INT_FREELIST_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_INT_FREELIST_OBJ) $(LIBS_$(EMBED_INT_FREELIST_VARIANT))
.PHONY: embed-int-freelist-test
embed-int-freelist-test: build/$(EMBED_INT_FREELIST_VARIANT)/test_embed_integer_freelist
	@echo "Embed integer freelist test built: $<"

# #2481: the typed scheduler handle seam, linked against the suite variant.
TASK_HANDLES_VARIANT ?= release
TASK_HANDLES_OBJ := $(filter-out build/$(TASK_HANDLES_VARIANT)/main.o,$(OBJ_$(TASK_HANDLES_VARIANT)))
build/$(TASK_HANDLES_VARIANT)/test_task_handles: tests/test_task_handles.c $(TASK_HANDLES_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(TASK_HANDLES_VARIANT)) -I$(SRC_DIR) -o $@ $< $(TASK_HANDLES_OBJ) $(LIBS_$(TASK_HANDLES_VARIANT))
.PHONY: task-handles-test
task-handles-test: build/$(TASK_HANDLES_VARIANT)/test_task_handles
	@echo "Task handle test built: $<"

# #1171: one-writer compatibility and real setter routing; reuse the owning
# variant without changing the CLI alias. GNU-style --wrap is test-only and
# confined to Linux linking; portable runtime objects are unchanged.
LOOP_COUNTER_VARIANT ?= release
.PHONY: loop-counter-sequential-test
ifeq ($(shell uname -s),Linux)
LOOP_COUNTER_OBJ := $(filter-out build/$(LOOP_COUNTER_VARIANT)/main.o,$(OBJ_$(LOOP_COUNTER_VARIANT)))
build/$(LOOP_COUNTER_VARIANT)/test_loop_counter_sequential: tests/test_loop_counter_sequential.c $(LOOP_COUNTER_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile VERSION tools/werror_flags.txt
	$(CC) $(FLAGS_$(LOOP_COUNTER_VARIANT)) -I$(SRC_DIR) -Wl,--wrap=env_set_local -o $@ $< $(LOOP_COUNTER_OBJ) $(LIBS_$(LOOP_COUNTER_VARIANT))
loop-counter-sequential-test: build/$(LOOP_COUNTER_VARIANT)/test_loop_counter_sequential
	@echo "Sequential loop counter test built: $<"
else
loop-counter-sequential-test:
	@echo "loop-counter-sequential-test requires Linux GNU-style --wrap linking" >&2
	@exit 2
endif

TRACE_CORRESPONDENCE_VARIANT ?= release
TRACE_CORRESPONDENCE_OBJ := $(filter-out build/$(TRACE_CORRESPONDENCE_VARIANT)/main.o,$(OBJ_$(TRACE_CORRESPONDENCE_VARIANT)))
build/$(TRACE_CORRESPONDENCE_VARIANT)/test_trace_correspondence: tests/test_trace_correspondence.c $(TRACE_CORRESPONDENCE_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(TRACE_CORRESPONDENCE_VARIANT)) -I$(SRC_DIR) -o $@ $< $(TRACE_CORRESPONDENCE_OBJ) $(LIBS_$(TRACE_CORRESPONDENCE_VARIANT))
.PHONY: trace-correspondence-test
trace-correspondence-test: build/$(TRACE_CORRESPONDENCE_VARIANT)/test_trace_correspondence
	@echo "Trace correspondence test built: $<"

# #1637: db parameter binding without a PostgreSQL server -- the test
# includes src/ext_db.c (static db_build_query) and links the server-db
# variant's other objects.
DB_PARAMS_OBJ := $(filter-out build/server-db/main.o build/server-db/ext_db.o,$(OBJ_server-db))
build/server-db/test_db_params: tests/test_db_params.c $(SRC_DIR)/ext_db.c $(DB_PARAMS_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_server-db) -I$(SRC_DIR) -o $@ $< $(DB_PARAMS_OBJ) $(LIBS_server-db)
.PHONY: db-params-test
db-params-test: build/server-db/test_db_params
	@echo "DB params test built: $<"

# R2.5: actual nonfinite tape round trips and production JSON/store decoders.
IEEE_IO_VARIANT ?= release
IEEE_TAPE_OBJ := $(filter-out build/$(IEEE_IO_VARIANT)/main.o,$(OBJ_$(IEEE_IO_VARIANT)))
IEEE_DECODER_OBJ := $(filter-out build/$(IEEE_IO_VARIANT)/ext_store.o,$(IEEE_TAPE_OBJ))
build/$(IEEE_IO_VARIANT)/test_nonfinite_tape: tests/phase2/nonfinite_tape.c $(IEEE_TAPE_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(IEEE_IO_VARIANT)) -I$(SRC_DIR) -o $@ $< $(IEEE_TAPE_OBJ) $(LIBS_$(IEEE_IO_VARIANT))
build/$(IEEE_IO_VARIANT)/test_decoder_overflow: tests/phase2/decoder_overflow.c $(SRC_DIR)/ext_store.c $(IEEE_DECODER_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(IEEE_IO_VARIANT)) -I$(SRC_DIR) -o $@ $< $(IEEE_DECODER_OBJ) $(LIBS_$(IEEE_IO_VARIANT))
.PHONY: nonfinite-tape-test decoder-overflow-test
nonfinite-tape-test: build/$(IEEE_IO_VARIANT)/test_nonfinite_tape
	$<
decoder-overflow-test: build/$(IEEE_IO_VARIANT)/test_decoder_overflow
	$<

TRACE_CONTEXT_VARIANT ?= release
TRACE_CONTEXT_OBJ := $(filter-out build/$(TRACE_CONTEXT_VARIANT)/main.o,$(OBJ_$(TRACE_CONTEXT_VARIANT)))
build/$(TRACE_CONTEXT_VARIANT)/test_trace_context: tests/test_trace_context.c $(TRACE_CONTEXT_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(TRACE_CONTEXT_VARIANT)) -I$(SRC_DIR) -o $@ $< $(TRACE_CONTEXT_OBJ) $(LIBS_$(TRACE_CONTEXT_VARIANT))
.PHONY: trace-context-test
trace-context-test: build/$(TRACE_CONTEXT_VARIANT)/test_trace_context
	@echo "Trace context test built: $<"

# #1463: structural intern ownership against the owning runtime variant.
# No CLI relink; the fixture holds test references throughout teardown.
INTERN_OWNER_VARIANT ?= release
INTERN_OWNER_OBJ := $(filter-out build/$(INTERN_OWNER_VARIANT)/main.o,$(OBJ_$(INTERN_OWNER_VARIANT)))
build/$(INTERN_OWNER_VARIANT)/test_intern_owners: tests/test_intern_owners.c $(INTERN_OWNER_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(INTERN_OWNER_VARIANT)) -I$(SRC_DIR) -o $@ $< $(INTERN_OWNER_OBJ) $(LIBS_$(INTERN_OWNER_VARIANT))
.PHONY: intern-owner-test
intern-owner-test: build/$(INTERN_OWNER_VARIANT)/test_intern_owners
	@echo "Intern owner structural oracle built: $<"

# #1665 follow-up: planted stale reads of the NUM freelist and the parked call
# env, against the owning (ASan) variant; no CLI relink. Suite [0fg].
POOL_POISON_VARIANT ?= asan
POOL_POISON_OBJ := $(filter-out build/$(POOL_POISON_VARIANT)/main.o,$(OBJ_$(POOL_POISON_VARIANT)))
build/$(POOL_POISON_VARIANT)/test_pool_poison: tests/test_pool_poison.c $(POOL_POISON_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(POOL_POISON_VARIANT)) -I$(SRC_DIR) -o $@ $< $(POOL_POISON_OBJ) $(LIBS_$(POOL_POISON_VARIANT))
.PHONY: pool-poison-test
pool-poison-test: build/$(POOL_POISON_VARIANT)/test_pool_poison
	@echo "Pool poison plants built: $<"

# #2754: the #1661-class fixture. A CLI of the named variant whose call entries
# skip the binds of unsent parameters (-DEIGS_TEST_HOOK_UNDERARITY, eigenscript.h),
# so suite [0fgd] can ask which checked build notices. Only the TUs holding a
# call entry are recompiled, into their own objdir; the rest are the variant's
# own objects. Never relinked to src/eigenscript, never in a shipping build.
UNDERARITY_HOOKS_VARIANT ?= asan
UNDERARITY_FLAGS := $(FLAGS_$(UNDERARITY_HOOKS_VARIANT)) -DEIGS_TEST_HOOK_UNDERARITY
UNDERARITY_HOOKS_TU := vm vm_jit builtins builtins_tensor task
UNDERARITY_HOOKS_DIR := build/$(UNDERARITY_HOOKS_VARIANT)/underarity-hooks
UNDERARITY_HOOKS_OBJ := $(filter-out $(patsubst %,build/$(UNDERARITY_HOOKS_VARIANT)/%.o,$(UNDERARITY_HOOKS_TU)),$(OBJ_$(UNDERARITY_HOOKS_VARIANT))) \
	$(patsubst %,$(UNDERARITY_HOOKS_DIR)/%.o,$(UNDERARITY_HOOKS_TU))
$(UNDERARITY_HOOKS_DIR)/%.o: $(SRC_DIR)/%.c $(wildcard $(SRC_DIR)/*.h) Makefile VERSION tools/werror_flags.txt
	@mkdir -p $(@D)
	$(CC) $(UNDERARITY_FLAGS) -c $< -o $@
$(UNDERARITY_HOOKS_DIR)/eigenscript: $(UNDERARITY_HOOKS_OBJ)
	$(CC) $(FLAGS_$(UNDERARITY_HOOKS_VARIANT)) -o $@ $(UNDERARITY_HOOKS_OBJ) $(LIBS_$(UNDERARITY_HOOKS_VARIANT))
.PHONY: underarity-hooks
underarity-hooks: $(UNDERARITY_HOOKS_DIR)/eigenscript
	@echo "Under-arity test-hooks CLI built: $<"

# #1056: use the same variant as the CLI under test, without relinking it.
ROAD_VARIANT ?= release
EMBED_ROADS_OBJ := $(filter-out build/$(ROAD_VARIANT)/main.o,$(OBJ_$(ROAD_VARIANT)))
build/$(ROAD_VARIANT)/embed_roads: $(SRC_DIR)/embed_roads.c $(EMBED_ROADS_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(ROAD_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_ROADS_OBJ) $(LIBS_$(ROAD_VARIANT))
embed-roads: build/$(ROAD_VARIANT)/embed_roads
	@echo "Embed road test built: $<"

server-db: build/server-db/eigenscript
	$(call RELINK,server-db)
	@echo "EigenScript $(VERSION) (server: http+net+db) built. Binary: $$(du -sh build/server-db/eigenscript | cut -f1)"

# Python loads the driver into an unsanitized process. Keep the runtime's
# defines and optimization, and discard unrelated runtime entry points.
.PHONY: http-status-driver
http-status-driver:
	$(CC) $(WERROR_FLAGS) $(filter -D% -O% -U%,$(FLAGS_$(HTTP_VARIANT))) -I$(SRC_DIR) \
	    -shared -fPIC -fvisibility=hidden -ffunction-sections -fdata-sections \
	    -Wl,$(if $(filter Darwin,$(shell uname -s)),-dead_strip,--gc-sections) \
	    tests/http_fetch_status.c -o "$(HTTP_DRIVER)"

server: build/server/eigenscript
	$(call RELINK,server)
	@echo "EigenScript $(VERSION) (server: http+net) built. Binary: $$(du -sh build/server/eigenscript | cut -f1)"


# Keep libz optional. Calling inflate on a release build reports
# the missing capability without linking libz.
zlib: build/zlib/eigenscript
	$(call RELINK,zlib)
	@echo "EigenScript $(VERSION) (zlib) built. Binary: $$(du -sh build/zlib/eigenscript | cut -f1)"


# The label floor first (#1379): a runner overwritten by a generated plan has no
# sections and no epilogue, so it ran nothing and exited 0.
test: build sandbox-intern-test fsync-test-hooks
	$(AUX_REFRESH)
	bash tools/suite_label_check.sh
	cd tests && bash run_all_tests.sh

# Contributor fast local gate (#1347): only the suite sections the diff against
# BASE touches (working tree + untracked). CI still runs the whole suite.
BASE ?= origin/main
test-changed: export EIGS_SUITE_CHANGED := $(value BASE)
test-changed: build
	$(AUX_REFRESH)
	bash tools/suite_label_check.sh
	cd tests && bash run_all_tests.sh

# Contributor precheck (#1264): the repo's static gates in well under a minute,
# one line per gate. Needs no build (gates that need a binary SKIP without one).
precheck:
	bash tools/precheck.sh

# The floor's anchor (#1777): tools/observer_oracle/build_anchor.sh under env -i
# with only HOME, PATH=/usr/bin:/bin and XDG_CACHE_HOME (when set), so nothing in
# this shell or this make reaches the tag's build: not CC or CFLAGS, not MAKEFLAGS
# or MAKEFILES, not CPATH or LIBRARY_PATH, not a PATH override. It needs the
# v0.46.0 tag, and git, flock and sha256sum in /usr/bin or /bin.
OBSERVER_ANCHOR = env -i HOME="$$HOME" PATH=/usr/bin:/bin $${XDG_CACHE_HOME:+XDG_CACHE_HOME="$$XDG_CACHE_HOME"} bash tools/observer_oracle/build_anchor.sh
.PHONY: observer-anchor
observer-anchor:
	$(OBSERVER_ANCHOR)

# Observer predicates vs a mathematics-graded corpus (#1746). score.py exits 1 on a
# FINDING (tiers or forms disagree), a wrong verdict on a capability row or a lost
# floor verdict, and 2 on a harness error or a vacuous JIT-tier run; make turns
# either into its own exit 2. The committed floor applies by default (#1764): a
# verdict the v0.46.0 tag got right must stay right, re-measured on the anchor that
# observer-anchor builds, or reuses, in the user cache. FLOOR=<file>, on the command
# line or in the environment, names another floor; an empty FLOOR skips the floor
# and the anchor. EXPECT=ieee,int64 fails when an expected capability is absent
# (#1758). Both pass --declared tests/phase2/oracle_expect.txt: Phase 2's known-
# wrong capability verdicts, each with its recover round (#1830); an undeclared
# wrong verdict or a stale declaration fails; the rows stay through the landing of #1776, and the file must be empty
# before the next release is cut (tools/phase2_cost.sh --final). CI calls score.py directly, through
# tools/observer_oracle/ci_lane.sh (the required check `observer oracle (floor)`).
.PHONY: observer-oracle
observer-oracle: FLOOR ?= tools/observer_oracle/floor.json
observer-oracle: build
	$(if $(FLOOR),$(OBSERVER_ANCHOR))
	python3 tools/observer_oracle/score.py src/eigenscript $(if $(FLOOR),--floor $(FLOOR)) $(if $(EXPECT),--expect $(EXPECT)) --declared tests/phase2/oracle_expect.txt


install: build lsp dap
	mkdir -p $(PREFIX)/bin
	mkdir -p $(PREFIX)/lib/eigenscript
	cp $(BINARY) $(PREFIX)/bin/eigenscript
	cp $(LSP_BINARY) $(PREFIX)/bin/eigenlsp
	cp $(DAP_BINARY) $(PREFIX)/bin/eigsdap
	chmod +x $(PREFIX)/bin/eigenscript $(PREFIX)/bin/eigenlsp $(PREFIX)/bin/eigsdap
	cp lib/*.eigs $(PREFIX)/lib/eigenscript/
	@echo "Installed: $(PREFIX)/bin/eigenscript (v$(VERSION))"
	@echo "Installed: $(PREFIX)/bin/eigenlsp (v$(VERSION))"
	@echo "Installed: $(PREFIX)/bin/eigsdap (v$(VERSION))"
	@echo "Stdlib:    $(PREFIX)/lib/eigenscript/"

# Library completion includes every module and the public API entries.
$(SRC_DIR)/lsp_stdlib_index.h: $(wildcard lib/*.eigs) tools/gen_lsp_stdlib_index.sh tools/api_reference.py docs/design/stdlib-dispositions.md
	bash tools/gen_lsp_stdlib_index.sh

# Builtin half of the same idea (#742): names from the registration seams +
# ext_names.h, hover detail from attached API entries. Reserved report
# forms are excluded using lexer.c. Commit the generated header for review.
# No number sign may appear in this line: GNU make 3.81 (macOS) starts a
# comment at one even inside a function call. Octal 043 is that character.
LSP_BUILTIN_DOC_SRCS := $(shell awk 'NF == 1 && substr($$1, 1, 1) != "\043" { print $$1 }' tools/lsp_builtin_index_sources.txt)
$(SRC_DIR)/lsp_builtin_index.h: $(LSP_BUILTIN_DOC_SRCS) $(SRC_DIR)/ext_names.h \
		$(SRC_DIR)/lexer.c tools/api_reference.py tools/gen_lsp_builtin_index.sh \
		tools/lsp_builtin_index_sources.txt
	bash tools/gen_lsp_builtin_index.sh

# Real file targets (#825): rebuilt when their sources, any header, the
# Makefile, or VERSION change — so `make` after a VERSION bump relinks
# them instead of leaving version-skewed binaries for the #411 tape gate
# to refuse. `lsp`/`dap` stay as the phony entry points.
# Both tools use the same runtime flags, without the release interpreter's
# graphics extension. Keep these objects separate from hosted and sanitizer
# variants. A suite can build the tools in either order or in parallel.
AUX_DIR := build/aux/$(notdir $(lastword $(CC)))
AUX_FLAGS := $(CFLAGS) $(DEFS_OFF) $(VERDEF)
LSP_OBJ := $(patsubst $(SRC_DIR)/%.c,$(AUX_DIR)/%.o,$(LSP_SOURCES))
DAP_OBJ := $(patsubst $(SRC_DIR)/%.c,$(AUX_DIR)/%.o,$(DAP_SOURCES))
$(AUX_DIR):
	@mkdir -p $@
$(AUX_DIR)/%.o: $(SRC_DIR)/%.c Makefile VERSION tools/werror_flags.txt | $(AUX_DIR)
	$(CC) $(AUX_FLAGS) -MMD -MP -c $< -o $@
$(AUX_DIR)/eigenlsp.o: $(SRC_DIR)/lsp_stdlib_index.h $(SRC_DIR)/lsp_builtin_index.h
-include $(sort $(LSP_OBJ:.o=.d) $(DAP_OBJ:.o=.d))

$(LSP_BINARY): $(LSP_OBJ) $(wildcard $(SRC_DIR)/*.h)
	$(CC) $(AUX_FLAGS) -o $@ $(LSP_OBJ) $(LDFLAGS)
	@echo "EigenScript LSP $(VERSION) built. Binary: $$(du -sh $(LSP_BINARY) | cut -f1)"

lsp: $(LSP_BINARY)

# Keep the sanitizer LSP separate from src/eigenlsp. CFLAGS is not a make
# dependency, so rebuilding that shared path with an override can silently run
# a newer release binary instead (#1365), and a real rebuild leaves local
# release tests pointing at the instrumented executable.
#
# eigenlsp.o is compiled with the SAME variant's flags as the runtime objects
# it links, so the LSP TU and the runtime agree on every EIGENSCRIPT_EXT_*
# define. Under `asan-server` that means ext_http/ext_net are linked in; the
# sanitizer flags (ASAN_FLAGS) are identical across both variants.
#
# An invalid LSP_ASAN_VARIANT is refused only when lsp-asan is actually built
# (the $(error) sits in that recipe, which make expands even under -n), so a
# stray value in the environment does not break `make clean`, `make test`, etc.
ifeq ($(filter $(LSP_ASAN_VARIANT),$(LSP_ASAN_VARIANTS_OK)),)
lsp-asan:
	$(error LSP_ASAN_VARIANT='$(LSP_ASAN_VARIANT)' is not an ASan variant (allowed: $(LSP_ASAN_VARIANTS_OK)))
else
LSP_ASAN_DIR := build/$(LSP_ASAN_VARIANT)/lsp
LSP_ASAN_RUNTIME_OBJ := $(filter-out $(patsubst $(SRC_DIR)/%.c,build/$(LSP_ASAN_VARIANT)/%.o,$(CLI_ONLY)),$(OBJ_$(LSP_ASAN_VARIANT)))
$(LSP_ASAN_DIR)/eigenlsp.o: $(SRC_DIR)/eigenlsp.c $(SRC_DIR)/lsp_stdlib_index.h $(SRC_DIR)/lsp_builtin_index.h $(wildcard $(SRC_DIR)/*.h) Makefile VERSION tools/werror_flags.txt | $(LSP_ASAN_DIR)
	$(CC) $(FLAGS_$(LSP_ASAN_VARIANT)) -MMD -MP -c $< -o $@
$(LSP_ASAN_DIR):
	@mkdir -p $@
-include $(LSP_ASAN_DIR)/eigenlsp.d

$(LSP_ASAN_BINARY): $(LSP_ASAN_DIR)/eigenlsp.o $(LSP_ASAN_RUNTIME_OBJ)
	$(CC) $(FLAGS_$(LSP_ASAN_VARIANT)) -o $@ $^ $(LIBS_$(LSP_ASAN_VARIANT))
	@echo "EigenScript LSP $(VERSION) (ASan+UBSan, $(LSP_ASAN_VARIANT) runtime) built. Binary: $$(du -sh $@ | cut -f1)"

lsp-asan: $(LSP_ASAN_BINARY)
endif

# Bounded diagnostic-state witness: compile the actual LSP/trace sources in
# the test TU, against the requested runtime variant, without production hooks.
LSP_ARMING_VARIANT ?= release
LSP_ARMING_OBJ := $(filter-out $(patsubst $(SRC_DIR)/%.c,build/$(LSP_ARMING_VARIANT)/%.o,$(CLI_ONLY)) build/$(LSP_ARMING_VARIANT)/trace.o,$(OBJ_$(LSP_ARMING_VARIANT)))
build/$(LSP_ARMING_VARIANT)/test_lsp_arming: tests/test_lsp_arming.c $(SRC_DIR)/eigenlsp.c $(SRC_DIR)/trace.c $(LSP_ARMING_OBJ) $(SRC_DIR)/lsp_stdlib_index.h $(SRC_DIR)/lsp_builtin_index.h $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(LSP_ARMING_VARIANT)) -I$(SRC_DIR) -o $@ $< $(LSP_ARMING_OBJ) $(LIBS_$(LSP_ARMING_VARIANT))
.PHONY: lsp-arming-test
lsp-arming-test: build/$(LSP_ARMING_VARIANT)/test_lsp_arming

$(DAP_BINARY): $(DAP_OBJ) $(wildcard $(SRC_DIR)/*.h)
	$(CC) $(AUX_FLAGS) -o $@ $(DAP_OBJ) $(LDFLAGS)
	@echo "EigenScript DAP $(VERSION) built. Binary: $$(du -sh $(DAP_BINARY) | cut -f1)"

dap: $(DAP_BINARY)

jit-smoke:
	$(CC) -Wall -Wextra $(WERROR_FLAGS) -O2 -o /tmp/jit_smoke $(SRC_DIR)/jit.c $(SRC_DIR)/jit_smoke.c -lm
	/tmp/jit_smoke

# Dedicated CLI used to observe that both sync builtins reach fsync(2).  The
# hook implementation and define are absent from every shipping variant.
FSYNC_FLAGS := $(CFLAGS) $(DEFS_OFF) $(VERDEF) -DEIGS_TEST_HOOKS
build/test/eigenscript_fsync_hooks: $(SOURCES) tests/fsync_test_hook.c $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	@mkdir -p $(@D)
	$(CC) $(FSYNC_FLAGS) -o $@ $(SOURCES) tests/fsync_test_hook.c $(LDFLAGS) -ldl

fsync-test-hooks: build/test/eigenscript_fsync_hooks

# Preserve shell quoting in macro values. Each row names a build, its
# translation units and the flags those units actually receive.
.PHONY: print-narrowing-profiles
print-narrowing-profiles:
	$(foreach V,$(VARIANTS),$(info $(V)|$(SRC_V_$(V))|$(FLAGS_$(V))))
	@:

# #1763: always sanitize the standalone helper oracle, even in release and
# build.sh suite lanes. No runtime objects or variant alias are involved.
build/test/test_float_int: tests/test_float_int.c src/float_int.c src/float_int.h src/int_narrow.h Makefile tools/werror_flags.txt
	@mkdir -p $(@D)
	$(CC) -Wall -Wextra $(WERROR_FLAGS) -O1 -g \
		-fsanitize=undefined,float-cast-overflow -fno-sanitize-recover=all \
		-I$(SRC_DIR) -o $@ $< src/float_int.c -lm

.PHONY: float-int-test
float-int-test: build/test/test_float_int
	CC="$(CC)" python3 tests/test_float_int_types.py
	./build/test/test_float_int

# Deliberately invalid local operand used only as the jit-checked lane's
# positive control. The scanner accepts it, then the emitted witness aborts.
jit-checked-plant:
	$(CC) -Wall -Wextra $(WERROR_FLAGS) -O2 -DEIGS_JIT_CHECKED -o /tmp/jit_checked_plant \
		$(SRC_DIR)/jit.c $(SRC_DIR)/jit_checked.c $(SRC_DIR)/jit_smoke.c -lm

EMBED_SOURCES := $(filter-out $(CLI_ONLY),$(SOURCES))

# Single-file amalgamation (#397): "copy two files, call eigs_open".
# build/eigenscript_all.c (self-contained, system headers only) + the public
# build/eigs_embed.h. Source list is read from SOURCES above — no second list.
amalgamation:
	bash tools/amalgamate.sh build

# Static library for embedding — the minimal (zero-dependency) build; optional
# extensions stay opt-in.
lib:
	@mkdir -p build/obj
	@for f in $(EMBED_SOURCES); do \
		$(CC) $(CFLAGS) -DEIGENSCRIPT_EXT_HTTP=0 \
			-DEIGENSCRIPT_EXT_DB=0 -DEIGENSCRIPT_VERSION='"$(VERSION)"' \
			-c $$f -o build/obj/$$(basename $$f .c).o || exit 1; \
	done
	ar rcs libeigenscript.a build/obj/*.o
	@echo "libeigenscript.a built ($$(du -sh libeigenscript.a | cut -f1))"

# Phase 10 embedding API smoke test — the host harness linked against the
# AMALGAMATION (not the raw source list), so the two-file artifact can never
# silently rot: if amalgamate.sh drifts, this fails in CI.
# #885: the CONCURRENT half of the multi-state embedding promise. Sibling of
# embed-smoke, which covers multi-state SWITCHING on one thread; nothing
# covered two states running at the same time, and `pthread_create` appeared
# nowhere in src/embed_smoke.c or any tests/*.sh. Carries its own planted
# fault — a shared file-scope global — so three green rows cannot mean "the
# harness never raced".
embed-concurrent: amalgamation
	$(CC) $(CFLAGS) -Ibuild -o /tmp/embed_concurrent $(SRC_DIR)/embed_concurrent.c build/eigenscript_all.c \
		-lm -lpthread
	/tmp/embed_concurrent

embed-smoke: amalgamation
	$(CC) $(CFLAGS) -Ibuild -o /tmp/embed_smoke $(SRC_DIR)/embed_smoke.c build/eigenscript_all.c \
		-lm -lpthread
	/tmp/embed_smoke
	EIGS_STRICT=0 /tmp/embed_smoke
	$(CC) $(CFLAGS) -DEIGS_TEST_HOOKS -Ibuild -o /tmp/hash_key_embed tests/hash_key_embed.c \
		build/eigenscript_all.c tests/fsync_test_hook.c -lm -lpthread
	/tmp/hash_key_embed

# The amalgamation smoke above is a release control, not a leak check.  Link
# the same owning host against the real sanitizer objects so state teardown is
# observed by LeakSanitizer (#1608).
embed-smoke-asan embed-smoke-asan-server: embed-smoke-%: %
	$(CC) $(FLAGS_$*) -o /tmp/embed_smoke_$* $(SRC_DIR)/embed_smoke.c \
		$(filter-out build/$*/main.o,$(OBJ_$*)) $(LIBS_$*)
	@readelf -Ws /tmp/embed_smoke_$* | grep -q '__asan_init'
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 \
		/tmp/embed_smoke_$*
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 EIGS_STRICT=0 \
		/tmp/embed_smoke_$*

# #2806: link the snapshot fixture to the diagnostic variant's runtime.
diagnostic_tests := diagnostic-flags-ichit diagnostic-flags-asan diagnostic-flags-asan-server
.PHONY: $(diagnostic_tests)
$(diagnostic_tests): diagnostic-flags-%: build/%/eigenscript
	$(CC) $(FLAGS_$*) -I$(SRC_DIR) -o build/$*/test_diagnostic_flags tests/test_diagnostic_flags.c \
		$(filter-out build/$*/main.o,$(OBJ_$*)) $(LIBS_$*)
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1 build/$*/test_diagnostic_flags

embed-smoke-asan embed-smoke-asan-server: embed-smoke-%: diagnostic-flags-%

# Same smoke against the gfx variant's objects: pins that the embed API's
# env is composed by the ONE registration seam (#742 — pre-fix, only the
# CLI registered gfx, so this exact link had no gfx builtins). Registration
# needs no SDL init, so this runs headless.
embed-smoke-gfx: build
	$(CC) $(FLAGS_release) -o /tmp/embed_smoke_gfx $(SRC_DIR)/embed_smoke.c \
		$(filter-out build/release/main.o,$(OBJ_release)) \
		-lm -lpthread $(LIBS_release)
	/tmp/embed_smoke_gfx
	EIGS_STRICT=0 /tmp/embed_smoke_gfx

# Exercise the actual polling builtin using the owning graphics-capable variant.
UI_INPUT_VARIANT ?= release
UI_INPUT_OBJ := $(filter-out build/$(UI_INPUT_VARIANT)/main.o,$(OBJ_$(UI_INPUT_VARIANT)))
build/$(UI_INPUT_VARIANT)/ui_sdl_input: tests/ui_sdl_input.c $(UI_INPUT_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(UI_INPUT_VARIANT)) -I$(SRC_DIR) $$(sdl2-config --cflags) -o $@ $< $(UI_INPUT_OBJ) $(LIBS_$(UI_INPUT_VARIANT)) $$(sdl2-config --libs)
ui-sdl-input-gfx: build/$(UI_INPUT_VARIANT)/ui_sdl_input
	SDL_VIDEODRIVER=dummy build/$(UI_INPUT_VARIANT)/ui_sdl_input

# Include ext_gfx.c to exercise the poller with a deterministic SDL queue.
GFX_DRAG_OBJ := $(filter-out build/release/main.o build/release/ext_gfx.o,$(OBJ_release))
build/release/test_gfx_drag: tests/test_gfx_drag.c $(SRC_DIR)/ext_gfx.c $(GFX_DRAG_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_release) -I$(SRC_DIR) -o $@ $< $(GFX_DRAG_OBJ) $(LIBS_release)

# Real-X11 regressions belong in the Linux extensions lane, not the portable
# suite. Require both scripts' success and their promised positive evidence.
gfx-x11-regressions: build build/release/test_gfx_drag
	build/release/test_gfx_drag
	python3 tests/test_gfx_signal_cleanup.py
	@set -eu; output=$$(mktemp); trap 'rm -f "$$output"' EXIT HUP INT TERM; \
	status=0; bash tests/test_gfx_utf8_title.sh >"$$output" 2>&1 || status=$$?; \
	cat "$$output"; [ "$$status" -eq 0 ]; \
	grep -q '^  PASS: all four ICCCM/EWMH title transitions$$' "$$output"; \
	status=0; bash tests/test_gfx_ctype_locale.sh >"$$output" 2>&1 || status=$$?; \
	cat "$$output"; [ "$$status" -eq 0 ]; \
	grep -q '^  PASS: gfx leaves byte-oriented ctype answers replay-deterministic$$' "$$output"; \
	grep -q '^  PASS: LC_CTYPE after SDL loading is C.UTF-8$$' "$$output"

# AddressSanitizer + UndefinedBehaviorSanitizer build. Catches
# use-after-free, buffer overflow, leaks, and undefined behavior that
# the normal -O2 build silently tolerates. ~2x slower; for testing only.
# The full suite runs leak-clean, so leave leak detection on:
#   make asan && cd tests && ASAN_OPTIONS=detect_leaks=1 bash run_all_tests.sh
asan: build/asan/eigenscript
	$(call RELINK,asan)
	@echo "EigenScript $(VERSION) (asan+ubsan) built. Binary: $(BINARY)"

# ASan+UBSan over the server profile. The ordinary asan target now owns gfx.
asan-server: build/asan-server/eigenscript
	$(call RELINK,asan-server)
	@echo "EigenScript $(VERSION) (asan+ubsan, server) built. Binary: $(BINARY)"

# ThreadSanitizer build for the concurrency race gate (tests/test_tsan.sh).
# Complements ASan (which is not run with the thread checker). Run the tests
# under `setarch -R` — ThreadSanitizer needs ASLR disabled here (CLAUDE.md).
tsan: build/tsan/eigenscript
	$(call RELINK,tsan)
	@echo "EigenScript $(VERSION) (tsan) built. Binary: $(BINARY)"

# ThreadSanitizer over the server profile (#1139).
tsan-server: build/tsan-server/eigenscript
	$(call RELINK,tsan-server)
	@echo "EigenScript $(VERSION) (tsan, server) built. Binary: $(BINARY)"

# Plain -O1 -g minimal build for Valgrind/Memcheck (tests/valgrind_smoke.sh).
# No sanitizers — Valgrind shadows the uninstrumented binary at runtime, so it
# complements ASan/UBSan/TSan (uninit reads, UAF, definite/indirect leaks) on a
# system without instrumented libs. -O1 keeps optimizer-induced false positives
# down while giving usable stacks. Same minimal extension surface as asan.
valgrind: build/valgrind/eigenscript
	$(call RELINK,valgrind)
	@echo "EigenScript $(VERSION) (valgrind -O1 -g) built. Binary: $(BINARY)"

# Uninitialized-read hunter (the EigenOS #UD heisenbug class, see
# eigenscript.h EIGS_POISON). Fills xmalloc blocks, xrealloc grown tails and
# parked env-freelist arrays with 0xAA so a read of never-initialized memory
# fails deterministically on every link layout instead of reading glibc's
# benign zero pages. Run the suite against it, with the raw-malloc boundary
# poisoned too:
#   make poison && cd tests && MALLOC_PERTURB_=170 bash run_all_tests.sh
poison: build/poison/eigenscript
	$(call RELINK,poison)
	@echo "EigenScript $(VERSION) (poison 0xAA -O1 -g) built. Binary: $(BINARY)"

# #1665: the pool-off oracle build. Every per-thread Value/Env freelist and the
# call-env recycler are bypassed so each object is a real
# malloc/free. Release-equivalent flags otherwise (measure the pools alone):
#   make pool-off && cd tests && bash run_all_tests.sh
pool-off: build/pool-off/eigenscript
	$(call RELINK,pool-off)
	@echo "EigenScript $(VERSION) (pool-off, no freelists/call-env recycle) built. Binary: $(BINARY)"

# #1665: pool-off under ASan+UBSan. ASan now sees the lifetime of every object
# the pools used to keep "allocated" — run the suite here to surface the
# hidden-UAF class (#1661):
#   make asan-pool-off && cd tests && ASAN_OPTIONS=detect_leaks=1 bash run_all_tests.sh
asan-pool-off: build/asan-pool-off/eigenscript
	$(call RELINK,asan-pool-off)
	@echo "EigenScript $(VERSION) (asan+ubsan, pool-off) built. Binary: $(BINARY)"

# #1665 remaining per-layer arms: one pool off at a time, release-equivalent, so
# the Ir/RSS delta vs release prices that single layer (pre-registered rule 1:
# a layer whose solo removal costs <2% Ir on every workload is removed).
#   make pool-off-num && cd tests && TMPDIR=/tmp bash run_all_tests.sh   # etc.
pool-off-num: build/pool-off-num/eigenscript
	$(call RELINK,pool-off-num)
	@echo "EigenScript $(VERSION) (pool-off C1: Value NUM freelist off) built. Binary: $(BINARY)"
pool-off-callenv: build/pool-off-callenv/eigenscript
	$(call RELINK,pool-off-callenv)
	@echo "EigenScript $(VERSION) (pool-off C3: call-env recycling off) built. Binary: $(BINARY)"

# One pool off under ASan+UBSan (see FLAGS_asan-pool-off-num):
#   make asan-pool-off-num && cd tests && ASAN_OPTIONS=detect_leaks=1 \
#     EIGS_SUITE_SECTIONS='0fg 0fgb 87 101' bash run_all_tests.sh
asan-pool-off-num: build/asan-pool-off-num/eigenscript
	$(call RELINK,asan-pool-off-num)
	@echo "EigenScript $(VERSION) (asan+ubsan, NUM freelist off) built. Binary: $(BINARY)"
asan-pool-off-callenv: build/asan-pool-off-callenv/eigenscript
	$(call RELINK,asan-pool-off-callenv)
	@echo "EigenScript $(VERSION) (asan+ubsan, call-env recycling off) built. Binary: $(BINARY)"

# JIT slot witnesses (see FLAGS_jit-checked). Run the JIT-tier sections:
#   make jit-checked && cd tests && EIGS_SUITE_SECTIONS='82 100 129 130 0fd 0fe 73y 0fgd' bash run_all_tests.sh
jit-checked: build/jit-checked/eigenscript
	$(call RELINK,jit-checked)
	@echo "EigenScript $(VERSION) (jit-checked: emitted slot witnesses) built. Binary: $(BINARY)"

ichit: build/ichit/eigenscript
	$(call RELINK,ichit)
	@echo "EigenScript $(VERSION) (debug IC hit counters) built. Binary: $(BINARY)"

# #1758 R1.1 (see FLAGS_smi-trap): build it in a scratch tree, then
#   tools/phase2_check.sh --through R1.1 --smi-trap <tree>/src/eigenscript ...
smi-trap: build/smi-trap/eigenscript
	$(call RELINK,smi-trap)
	@echo "EigenScript $(VERSION) (smi-trap compatibility: checked slots; source trap retired in R1.3) built. Binary: $(BINARY)"


# Profile-guided optimization. Builds an instrumented binary, runs the
# DMG cpu_instrs workload to collect branch/edge counters, then rebuilds
# with -fprofile-use. Net win on cpu_instrs has been ~8%, mostly in the
# vm_run dispatch loop's branch layout. Override PGO_RUN to use a
# different workload (e.g. PGO_RUN="$(BINARY) myscript.eigs").
PGO_DIR ?= /tmp/eigs-pgo
PGO_RUN ?= cd $(HOME)/DMG && $(CURDIR)/$(BINARY) dmg.eigs roms/cpu_instrs.gb --cycles 200000 >/dev/null
pgo:
	@rm -rf $(PGO_DIR) && mkdir -p $(PGO_DIR)
	@rm -f $(BINARY)   # may be a variant symlink — never write through it
	$(CC) $(CFLAGS) -fprofile-generate=$(PGO_DIR) -o $(BINARY) $(SOURCES) \
		-DEIGENSCRIPT_EXT_HTTP=0 \
		\
		-DEIGENSCRIPT_EXT_DB=0 \
		-DEIGENSCRIPT_VERSION='"$(VERSION)"' \
		$(LDFLAGS)
	@echo "Instrumented binary built; running PGO workload..."
	@sh -c '$(PGO_RUN)'
	$(CC) $(CFLAGS) -fprofile-use=$(PGO_DIR) -fprofile-correction -o $(BINARY) $(SOURCES) \
		-DEIGENSCRIPT_EXT_HTTP=0 \
		\
		-DEIGENSCRIPT_EXT_DB=0 \
		-DEIGENSCRIPT_VERSION='"$(VERSION)"' \
		$(LDFLAGS)
	@echo "EigenScript $(VERSION) (PGO) built. Binary: $$(du -sh $(BINARY) | cut -f1)"

clean:
	rm -f $(BINARY) $(LSP_BINARY) $(SRC_DIR)/*.o /tmp/jit_smoke libeigenscript.a
	rm -rf build

coverage-clean:
	rm -f $(SRC_DIR)/*.gcda $(SRC_DIR)/*.gcno $(SRC_DIR)/*.gcov coverage.txt

coverage: coverage-clean
	@for src in $(SOURCES); do \
		obj=$${src%.c}.o; \
		$(CC) -O0 -g --coverage -Wall -Wextra $(WERROR_FLAGS) -c $$src -o $$obj \
			-DEIGENSCRIPT_EXT_HTTP=0 \
			\
			-DEIGENSCRIPT_EXT_DB=0 \
			-DEIGENSCRIPT_VERSION='"$(VERSION)"' || exit 1; \
	done
	@rm -f $(BINARY)   # may be a variant symlink — never write through it
	$(CC) --coverage -o $(BINARY) $(SOURCES:.c=.o) $(LDFLAGS)
	-cd tests && bash run_all_tests.sh > /dev/null 2>&1 || true
	@cd $(SRC_DIR) && gcov -n -b $(notdir $(SOURCES)) > ../coverage.txt 2>&1 || true
	@echo ""
	@echo "=== Coverage Summary (line % | branches taken at least once) ==="
	@echo "    Line coverage in the 80s routinely hides far weaker branch"
	@echo "    coverage (error/edge paths) — both numbers are shown so the"
	@echo "    gap is visible. The bug classes that bit before (#239 HTTP"
	@echo "    DoS, #231 JIT POP peephole) lived in untaken branches."
	@echo ""
	@sed "s/'//g" coverage.txt | awk '/^File/{f=$$2; next} /^Lines executed/&&f{ll=$$0; sub(/.*:/,"",ll); sub(/% of.*/,"",ll)} /^Taken at least once/&&f{tt=$$0; sub(/.*:/,"",tt); sub(/% of.*/,"",tt); printf "  %-24s lines %6s%%   branches %6s%%\n", f, ll, tt; f=""} /^No branches/&&f{printf "  %-24s lines %6s%%   branches    n/a\n", f, ll; f=""}'
	@echo ""
	@echo "Per-file .gcov reports written to $(SRC_DIR)/*.gcov"
	@echo "Run 'make coverage-clean' to remove coverage artifacts."


# fuzz/fuzz_stdin is the libFuzzer target's per-input body (fuzz_eigenscript.c)
# under a one-input stdin driver, so the CI smoke (fuzz/run_fuzz.sh) checks the
# contract the fuzzer runs, built with gcc and no libFuzzer (#1734).
fuzz: fuzz/fuzz_stdin.c fuzz/fuzz_eigenscript.c fuzz/fuzz_lsan.h $(FUZZ_SOURCES)
	$(CC) -g -fsanitize=address,undefined $(WERROR_FLAGS) -o fuzz/fuzz_stdin \
		fuzz/fuzz_stdin.c fuzz/fuzz_eigenscript.c $(FUZZ_SOURCES) \
		-DEIGENSCRIPT_EXT_HTTP=0 \
		\
		-DEIGENSCRIPT_EXT_DB=0 \
		-DEIGENSCRIPT_VERSION='"fuzz"' \
		-lm -lpthread
	@echo "Fuzz binary built. Usage: echo 'code' | ./fuzz/fuzz_stdin"

fuzz-run: fuzz
	@bash fuzz/run_fuzz.sh

# #2753, #2752: the pool-off fuzz builds. Both recycling pools are compiled out
# (-DEIGS_POOL_OFF), so a stale read after the pool would have handed the
# object back out is a heap-use-after-free here instead of a silent read of a
# live object. `make fuzz` above stays pooled: its parked objects are
# poisoned, which reports a different class (a read of a recycled env's
# leftover slot, #1661) that a fresh allocation hides.
#   fuzz/fuzz_<name>_stdin       gcc, ASan+UBSan, the one-input stdin driver
#                                (the CI smoke: fuzz/run_fuzz.sh --target ...)
#   fuzz/fuzz_<name>_libfuzzer   clang libFuzzer, for long runs
# <name> is eigenscript (programs), json, tape, embed or http: fuzz/fuzz_<name>.c.
# The runtime objects for the stdin targets are built once, in the
# fuzz-pool-off objdir, and linked into each.
FUZZ_POOL_OFF_TARGETS := json tape embed http
FUZZ_HEADERS := $(wildcard $(SRC_DIR)/*.h) fuzz/fuzz_embed_common.h fuzz/fuzz_lsan.h
fuzz/fuzz_%_stdin: fuzz/fuzz_%.c fuzz/fuzz_stdin.c $(OBJ_fuzz-pool-off) $(FUZZ_HEADERS) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_fuzz-pool-off) -o $@ fuzz/fuzz_stdin.c $< $(OBJ_fuzz-pool-off) -lm -lpthread
fuzz/fuzz_%_libfuzzer: fuzz/fuzz_%.c $(FUZZ_SOURCES) $(FUZZ_HEADERS) Makefile tools/werror_flags.txt
	clang -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all $(WERROR_FLAGS) \
		-o $@ $< $(FUZZ_SOURCES) $(FUZZ_DEFS) -lm -lpthread
fuzz/fuzz_http_stdin: fuzz/fuzz_http.c fuzz/fuzz_stdin.c $(OBJ_fuzz-http-pool-off) $(FUZZ_HEADERS) $(SRC_DIR)/ext_http.c Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_fuzz-http-pool-off) -o $@ fuzz/fuzz_stdin.c $< $(OBJ_fuzz-http-pool-off) -lm -lpthread -ldl
fuzz/fuzz_http_libfuzzer: fuzz/fuzz_http.c $(FUZZ_SOURCES) $(LLHTTP_SOURCES) $(FUZZ_HEADERS) $(SRC_DIR)/ext_http.c Makefile tools/werror_flags.txt
	clang -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all $(WERROR_FLAGS) \
		-o $@ $< $(FUZZ_SOURCES) $(LLHTTP_SOURCES) $(FUZZ_HTTP_DEFS) -lm -lpthread -ldl
fuzz-pool-off: fuzz/fuzz_eigenscript_stdin
	@echo "Pool-off fuzz binary built. Smoke: bash fuzz/run_fuzz.sh --target program-pool-off"
fuzz-targets: $(foreach t,$(FUZZ_POOL_OFF_TARGETS),fuzz/fuzz_$(t)_stdin)
	@echo "Fuzz targets built: $(FUZZ_POOL_OFF_TARGETS). Smoke: bash fuzz/run_fuzz.sh --target <name>"
fuzz-libfuzzer-pool-off: fuzz/fuzz_eigenscript_libfuzzer
	@echo "Pool-off libFuzzer binary built: fuzz/fuzz_eigenscript_libfuzzer"
fuzz-libfuzzer-targets: $(foreach t,$(FUZZ_POOL_OFF_TARGETS),fuzz/fuzz_$(t)_libfuzzer)
	@echo "libFuzzer targets built: $(foreach t,$(FUZZ_POOL_OFF_TARGETS),fuzz/fuzz_$(t)_libfuzzer)"

# libFuzzer harness — what OSS-Fuzz drives. The build flags here mirror
# the OSS-Fuzz contract: $$CC=clang, $$CFLAGS gets the sanitizer choice,
# $$LIB_FUZZING_ENGINE provides main(). Locally we just pass everything
# explicitly so a clean clone can reproduce the OSS-Fuzz build.
fuzz-libfuzzer: fuzz/fuzz_eigenscript.c fuzz/fuzz_lsan.h $(FUZZ_SOURCES)
	clang -g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all $(WERROR_FLAGS) \
		-o fuzz/fuzz_eigenscript \
		fuzz/fuzz_eigenscript.c $(FUZZ_SOURCES) \
		-DEIGENSCRIPT_EXT_HTTP=0 \
		\
		-DEIGENSCRIPT_EXT_DB=0 \
		-DEIGENSCRIPT_VERSION='"fuzz"' \
		-lm -lpthread
	@echo "libFuzzer binary built. Run: ./fuzz/fuzz_eigenscript fuzz/corpus/ -max_len=4096 -timeout=5"


version:
	@echo $(VERSION)

# Freestanding symbol gate (docs/internals/FREESTANDING.md as an assertion). Stage 1:
# compile the runtime with -DEIGENSCRIPT_FREESTANDING=1 and fail if it
# imports any symbol outside tools/freestanding_allowlist.txt. Stage 2: link
# the mini-libc/libm (src/freestanding/) in and fail unless the residue is
# exactly the kernel-owed HAL roots (tools/freestanding_hal_roots.txt).
freestanding-check:
	bash tools/freestanding_check.sh

# Mini-libc/libm differential vs glibc as the oracle (hosted). Bit/byte-exact
# for mem/str/ctype/strtol/strtod/qsort/rand48/snprintf and the exact libm
# subset; ulp-bounded for the transcendentals (bounds pinned in the harness).
freestanding-libc-diff:
	$(CC) -O2 -fno-builtin -ffp-contract=off -Wall -Wextra $(WERROR_FLAGS) \
		-o /tmp/eigs_libc_diff tests/freestanding_libc_diff.c \
		src/freestanding/mini_libc.c src/freestanding/mini_libm.c \
		src/freestanding/mini_fmt.c src/freestanding/mini_strtod.c src/float_int.c -lm
	/tmp/eigs_libc_diff

# RISC-V's fenv image is a single fcsr rather than x87 + MXCSR.  Build against
# the target musl and execute only those architecture-specific rows in qemu;
# the full differential above remains the native, glibc-oracle gate.
freestanding-libc-diff-riscv:
	python3 -m ziglang cc -target riscv64-linux-musl -O2 -fno-builtin \
		-ffp-contract=off -Wall -Wextra $(WERROR_FLAGS) -static \
		-o /tmp/eigs_libc_diff-riscv64 tests/freestanding_libc_diff.c \
		src/freestanding/mini_libc.c src/freestanding/mini_libm.c \
		src/freestanding/mini_fmt.c src/freestanding/mini_strtod.c src/float_int.c -lm
	qemu-riscv64 /tmp/eigs_libc_diff-riscv64 --fenv-only

# #1984: run #1674's old-2^32-boundary row on the actual 32-bit target.  The
# target is hosted musl solely so qemu can execute it; the symbol gate above
# checks the freestanding link and its kernel/compiler-runtime disposition.
freestanding-env-version-riscv32:
	python3 -m ziglang cc -target riscv32-linux-musl -O2 -static \
		$(WERROR_FLAGS) -Wno-atomic-alignment -DEIGENSCRIPT_EXT_HTTP=0 \
		-DEIGENSCRIPT_EXT_DB=0 \
		-o /tmp/eigenscript-riscv32 $(SOURCES) -lm -lpthread
	printf '%s\n' '#!/bin/sh' 'exec qemu-riscv32 /tmp/eigenscript-riscv32 "$$@"' > /tmp/eigenscript-riscv32-qemu
	chmod +x /tmp/eigenscript-riscv32-qemu
	BOOL_FUZZ_VCAP=unlimited EIGS_ENV_VERSION_SEED=4294967290 \
		bash tests/test_bool_fuzz.sh /tmp/eigenscript-riscv32-qemu

# Ordinary strict-shape descriptor producer; reuse the owning embed objects.
# This file target does not relink the CLI alias.
build/$(EMBED_OBSERVER_VARIANT)/strict_shape_descriptor: tests/strict_shape_descriptor.c $(EMBED_OBSERVER_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(EMBED_OBSERVER_VARIANT)) -I$(SRC_DIR) -o $@ $< $(EMBED_OBSERVER_OBJ) $(LIBS_$(EMBED_OBSERVER_VARIANT))

# #3283: link the suite's CLI with controlled regex failures in the host TU.
REGEX_VARIANT ?= release
REGEX_OBJ := $(filter-out build/$(REGEX_VARIANT)/builtins_host.o,$(OBJ_$(REGEX_VARIANT)))
build/$(REGEX_VARIANT)/test_regex_errors: tests/test_regex_errors.c $(SRC_DIR)/builtins_host.c $(REGEX_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(REGEX_VARIANT)) -I$(SRC_DIR) -o $@ $< $(REGEX_OBJ) $(LIBS_$(REGEX_VARIANT))

# #1575: direct history-writer boundary, including actual trace.c privately
# for metadata inspection. No production test hooks or CLI alias relink.
HISTORY_BOUNDARY_VARIANT ?= release
HISTORY_BOUNDARY_OBJ := $(filter-out build/$(HISTORY_BOUNDARY_VARIANT)/main.o build/$(HISTORY_BOUNDARY_VARIANT)/trace.o,$(OBJ_$(HISTORY_BOUNDARY_VARIANT)))
build/$(HISTORY_BOUNDARY_VARIANT)/test_trace_history_boundary: tests/test_trace_history_boundary.c $(SRC_DIR)/trace.c $(HISTORY_BOUNDARY_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(HISTORY_BOUNDARY_VARIANT)) -I$(SRC_DIR) -o $@ $< $(HISTORY_BOUNDARY_OBJ) $(LIBS_$(HISTORY_BOUNDARY_VARIANT))
.PHONY: trace-history-boundary-test
trace-history-boundary-test: build/$(HISTORY_BOUNDARY_VARIANT)/test_trace_history_boundary
	@echo "Trace history boundary test built: $<"

# R1.6d-D1: actual net_send client with raw stored bytes and a real socketpair.
build/phase2/net_byte_boundary_%: tests/phase2/net_byte_boundary.c src/ext_net.c build/phase2/eigenscript_all.c tools/werror_flags.txt
	$(CC) $(PHASE2_SLOT_FLAGS_$*) -Ibuild/phase2 -o $@ $< -lm -lpthread

# Witnesses for tools/make_lock_check.sh (#1940). With AFTER set, the recipe
# refuses to run unless that file exists, so a second make proves it started
# only after the first make's recipe wrote its DONE file. SESSION records the
# processes in this make's session, which must not include the lock holder.
.PHONY: tree-lock-smoke
tree-lock-smoke:
	@if [ -n "$(EIGS_LOCK_SMOKE_AFTER)" ] && [ ! -e "$(EIGS_LOCK_SMOKE_AFTER)" ]; then \
		echo "tree-lock-smoke: started before $(EIGS_LOCK_SMOKE_AFTER) existed" >&2; exit 1; \
	fi; \
	[ -z "$(EIGS_LOCK_SMOKE_MARKER)" ] || : > "$(EIGS_LOCK_SMOKE_MARKER)"; \
	sleep "$(or $(EIGS_LOCK_SMOKE_SLEEP),0)"; \
	[ -z "$(EIGS_LOCK_SMOKE_SESSION)" ] || ps -o args= -s "$$(ps -o sid= -p $$$$ | tr -d ' ')" > "$(EIGS_LOCK_SMOKE_SESSION)"; \
	[ -z "$(EIGS_LOCK_SMOKE_DONE)" ] || : > "$(EIGS_LOCK_SMOKE_DONE)"

GENERIC_OPS_VARIANT ?= release
GENERIC_OPS_OBJ := $(filter-out build/$(GENERIC_OPS_VARIANT)/main.o,$(OBJ_$(GENERIC_OPS_VARIANT)))
build/$(GENERIC_OPS_VARIANT)/generic_ops_operands.h: tests/generic_ops_gen.py | build/$(GENERIC_OPS_VARIANT)
	python3 $< --emit-c-header $@

build/$(GENERIC_OPS_VARIANT)/test_generic_ops: tests/test_generic_ops.c build/$(GENERIC_OPS_VARIANT)/generic_ops_operands.h $(GENERIC_OPS_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(GENERIC_OPS_VARIANT)) -I$(SRC_DIR) -Ibuild/$(GENERIC_OPS_VARIANT) -o $@ $< $(GENERIC_OPS_OBJ) $(LIBS_$(GENERIC_OPS_VARIANT))
.PHONY: generic-ops-test
generic-ops-test: build/$(GENERIC_OPS_VARIANT)/test_generic_ops

WEAK_VARIANT ?= release
WEAK_OBJ := $(filter-out build/$(WEAK_VARIANT)/main.o,$(OBJ_$(WEAK_VARIANT)))
build/$(WEAK_VARIANT)/test_weak_events: tests/test_weak_events.c $(WEAK_OBJ) $(wildcard $(SRC_DIR)/*.h) Makefile tools/werror_flags.txt
	$(CC) $(FLAGS_$(WEAK_VARIANT)) -I$(SRC_DIR) -o $@ $< $(WEAK_OBJ) $(LIBS_$(WEAK_VARIANT))
.PHONY: weak-events-test
weak-events-test: build/$(WEAK_VARIANT)/test_weak_events
	$<
