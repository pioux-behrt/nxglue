// nxglue_rt_glslc.h (the port entry's glslc rows, shape sdk-rows-3 i) against the compat headers (make binders-glslc):
// the eight import names get a row while no loaded module defines them and none once one does (a loaded glslc module
// wins); glslcInitialize answers 1, GetVersion 0, 0, the set-up rows leave the registers alone; a Compile* row ends in
// the library FATAL path with the caller's address in its message. SPDX-License-Identifier: MIT
#include <setjmp.h>
#include "hle.h"
#include "nxglue_rt_glslc.h"

// ---- the loader's symbol lookup (a fake: the names "loaded" modules define) and the FATAL path (captured)
static const char *t_defined;   // a name a loaded module defines (NULL: none)
uint64_t nxrt_symbol(const char *name) { return t_defined && !strcmp(name, t_defined) ? 0x7100001000ull : 0; }
static jmp_buf t_fatal_jb;
static int t_fatals;
void rt_fatal_trace(void) { t_fatals++; longjmp(t_fatal_jb, 1); }

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static const char *const t_names[] = {
    "glslcInitialize", "glslcFinalize", "glslcSetAllocator", "glslcGetVersion", "glslcGetDefaultOptions",
    "glslcCompile", "glslcCompilePreSpecialized", "glslcCompileSpecialized",
};
#define T_N (sizeof t_names / sizeof t_names[0])

// a Compile* row: FATAL (rt_fatal_trace never returns) with "from <caller>" in the message
static void t_compile_fatal(HostFn f, const char *name) {
    static char buf[1024];
    memset(buf, 0, sizeof buf);
    FILE *mem = fmemopen(buf, sizeof buf - 1, "w"), *saved = stderr;
    CHECK(mem != NULL);
    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[30] = 0x7100abcdefull;
    int before = t_fatals;
    stderr = mem;
    if (!setjmp(t_fatal_jb)) f(&c);
    stderr = saved;
    fclose(mem);
    CHECK(t_fatals == before + 1);
    CHECK(strstr(buf, "FATAL: glslc: ") && strstr(buf, name) && strstr(buf, "called from 7100abcdef"));
}

int main(void) {
    CHECK(T_N == 8);
    HostFn fn[T_N];
    for (size_t i = 0; i < T_N; i++) {                   // every name resolves, each to its own row
        fn[i] = nxrt_glslc__symbol(t_names[i]);
        CHECK(fn[i] != NULL);
        for (size_t j = 0; j < i; j++) CHECK(fn[i] != fn[j]);
    }
    CHECK(nxrt_glslc__symbol("glslcOther") == NULL);
    CHECK(nxrt_glslc__symbol("_ZN2nn2os5OtherEv") == NULL);
    t_defined = "glslcCompile";                          // a loaded module defines it: no row, the import binds there
    CHECK(nxrt_glslc__symbol("glslcCompile") == NULL);
    CHECK(nxrt_glslc__symbol("glslcInitialize") == fn[0]);
    t_defined = NULL;

    Cpu c;
    memset(&c, 0, sizeof c);
    c.x[0] = 0x7100002000ull, c.x[30] = 0x7100000040ull;
    fn[0](&c);                                           // glslcInitialize: 1 = ready
    CHECK(c.x[0] == 1);
    c.x[0] = 5, c.x[1] = 6;
    fn[3](&c);                                           // glslcGetVersion: 0, 0
    CHECK(c.x[0] == 0 && c.x[1] == 0);
    c.x[0] = 7, c.x[1] = 8, c.x[8] = 0x7100003000ull;
    fn[1](&c), fn[2](&c), fn[4](&c);                     // Finalize, SetAllocator, GetDefaultOptions: nothing changes
    CHECK(c.x[0] == 7 && c.x[1] == 8 && c.x[8] == 0x7100003000ull);
    for (size_t i = 5; i < T_N; i++) t_compile_fatal(fn[i], t_names[i]);
    if (fails) { fprintf(stderr, "t_glslc_rows: %d failure(s)\n", fails); return 1; }
    printf("t_glslc_rows: ok (8 names, Initialize 1, 3 Compile rows FATAL with the caller)\n");
    return 0;
}
