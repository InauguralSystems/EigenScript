/*
 * Filesystem utilities — reading a source file and resolving a module
 * request (#744). Implemented in fsutil.c.
 *
 * A leaf: no Value, no Env, nothing from the builtins layer. It is a separate
 * header rather than another block of the 1253-line eigenscript.h umbrella
 * because the consumers are specific and nameable — the VM's OP_IMPORT, the
 * compiler's observer-gate load pre-pass, main.c, fmt.c, lint_host.c, the
 * embedding API and load_file — and a TU that reads files should have to say
 * so.
 *
 * PROFILE: the whole implementation is gated (builtins_host.c's pattern).
 * With no filesystem the three resolvers are linkable stubs that resolve
 * nothing and `read_file_util` DOES NOT EXIST — guard its call sites on
 * `#if !EIGENSCRIPT_FREESTANDING`, callees included (compiler.c records what
 * happens when the guard covers the helper but not the callee: the release
 * and ASan suites stay green and the LINK step of `make freestanding-check`
 * breaks).
 */

#ifndef EIGENSCRIPT_FSUTIL_H
#define EIGENSCRIPT_FSUTIL_H

#include <stddef.h>
#include "eigenscript.h"   /* EIGENSCRIPT_FREESTANDING, eigs_current_file_dir */

#if !EIGENSCRIPT_FREESTANDING
#include <sys/types.h>
/* Whole file into a NUL-terminated heap buffer; NULL on any failure,
 * including a non-regular file (#314). Caller frees. Hosted only. */
char* read_file_util(const char *path, long *out_size);
/* What read_file_util would allocate for a file that it can open, for a check
 * before the read; 0 for anything else (the read then reports it). Hosted only. */
size_t source_file_bytes(const char *path);
/* Canonical containing directory of `path`. Hosted; caller frees. */
char *eigs_file_directory(const char *path);
/* Absolute executable path, captured before user chdir. Caller frees; NULL
 * if neither the platform lookup nor the startup argv/PATH fallback resolves. */
char *eigs_executable_path(const char *argv0);
/* Existing library directories in resolver priority order, realpath-deduped.
 * Uses the same chain as a lib/<module>.eigs request. Caller frees each of
 * the *count strings and the array (NULL when empty). Hosted only. */
char **eigs_lib_directories(const char *base, size_t *count);
/* The EK_IO message naming every root the chain tried. Hosted; caller frees. */
char *eigs_file_resolve_message(const char *operation, const char *base,
                                const char *path);
/* Owned HTTP socket; suppress SIGPIPE per send (MSG_NOSIGNAL), retaining the
 * caller's flags. The host's disposition, mask and pending signals are not
 * touched. Every *_no_sigpipe helper declared here has a production caller;
 * section [0f2] checks that (#1607). */
ssize_t eigs_send_no_sigpipe(int fd, const void *buf, size_t count, int flags);
#endif

/* One chain for import/load_file; base is the containing file's directory. */
int resolve_eigenscript_file_from(const char *base, const char *path,
                                   char *resolved, size_t resolved_cap);
/* Same chain, based at the executing chunk's directory. */
int resolve_eigenscript_file(const char *path, char *resolved, size_t resolved_cap);
/* #904: which part of the chain answered. The chain's tail steps are the
 * installed stdlib roots (`<prefix>/lib/eigenscript/`, `~/.local/lib/
 * eigenscript/`), and they answer a bare `<name>.eigs` request as well as
 * `lib/<name>.eigs` — so a STDLIB_ROOT hit on a bare request is the stdlib
 * itself, not a project file shadowing it. A package is a project hit
 * specifically from the eigs_modules walk. */
#define EIGS_RESOLVE_PROJECT       0
#define EIGS_RESOLVE_STDLIB_ROOT   1
#define EIGS_RESOLVE_PACKAGE       2
int resolve_eigenscript_file_from_ex(const char *base, const char *path,
                                      char *resolved, size_t resolved_cap,
                                      int *origin);
/* #1046: the ONE `import NAME` resolver -- project-first, then stdlib --
 * shared by the module loader and the observer gate's compile-time pass
 * (compiler.c). `shadowed` (optional) receives the stdlib path a distinct
 * project file shadows, else "". Returns EIGS_RESOLVE_PACKAGE for a
 * vendored entry, 1 for other hits and 0 for a miss. The freestanding
 * stub resolves nothing. */
int eigs_import_resolve(const char *base, const char *name,
                        char *resolved, size_t resolved_cap,
                        char *shadowed, size_t shadowed_cap);

#endif /* EIGENSCRIPT_FSUTIL_H */
