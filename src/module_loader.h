#ifndef EIGENSCRIPT_MODULE_LOADER_H
#define EIGENSCRIPT_MODULE_LOADER_H

#include "eigenscript.h"

/* Private to VM dispatch. name is borrowed from the calling chunk and
 * current_line is the IMPORT instruction's source line. Requires the active
 * interpreter thread and frame: they supply the source directory, execution
 * and replay context, and the state that owns the shared module cache.
 *
 * Returns an owned operand for the VM stack (the live module namespace on
 * success). Dispatch checks the thread's pending error after pushing it,
 * including errors raised while running the module's top-level code. */
Value *eigs_import_module(const char *name, int current_line);

#endif
