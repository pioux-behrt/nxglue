// module_alias (CONTRACTS r10, profile key module_alias): a module that is a byte copy of an earlier one except
// rodata is not lifted. The loader still maps and relocates it; it has no game code, its init/fini must not run, and
// an entry into its text is a FATAL naming it (rt/dispatch_impl.h). The list comes from mk/guestlifter.mk as
// gl_module_alias_set (r17; mk output GUESTLIFTER_ALIAS_PAIRS). Not included by generated code. SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

// The module the named one is an alias of ("subsdk0" for "sdk" with module_alias = sdk=subsdk0), or NULL. The port
// skips the init/fini of a module for which this is non-NULL.
const char *gl_module_alias(const char *name);
// r17: the pairs ("<alias>=<target> ...", NULL/"" none) the runtime answers from; before dispatch_init
void gl_module_alias_set(const char *pairs);
