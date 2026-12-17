// Memory tracer (memtrace.c)
#pragma once
#include <stdint.h>
void gfxhost__memtrace_start(void);
void gfxhost__memtrace_stop(void);   // stops and joins the tracer thread, if it runs
void gfxhost__memtrace_note(const char *what, uint64_t size, int type);  // a big allocation (>= 1 MB), for the trace
uint64_t gfxhost__vk_host_imported_bytes(void);  // exec.c: host memory imported into the driver (bytes)
