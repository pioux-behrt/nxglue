// nxglue_rt_diag.h in table mode (NXRT_DIAG_ROWS_TABLE, the port entry's form, shape sdk-rows e), run against the compat
// headers and libnxglue_rt (make binders-diag): every heaps name is found by nxrt_diag__symbol and nothing else is; the
// settings prefix is a run-time expression (the port's names.env_prefix) and a missing prefix reads the plain name;
// the hle_<name> bodies are weak, so a port's own strong copy (binders/tests/t_diag_rows_port.c) wins at link time.
// The cap is the typed SyshostDiagHost.stdalloc_cap_mb (shape sdk-rows-3 k), no defaults string.
// sys-host's diagnostics are stubbed (this tests the binding, sys-host t_diag tests the library). SPDX-License-Identifier: MIT
#include "hle.h"
#include "kernel.h"
static const char *t_prefix = "TPFX";
#define NXRT_DIAG_PREFIX t_prefix
static uint32_t t_cap = 3072;   // (the port table's .stdalloc_cap_mb, read at init: shape sdk-rows-3 k)
#define NXRT_DIAG_STDALLOC_CAP_MB t_cap
#define NXRT_DIAG_ROWS_TABLE 1
#include "nxglue_rt_diag.h"

// ---- sys-host stubs (the calls the binder makes)
static int t_inits, t_entries, t_heaps;
static char t_seen[64];
static uint32_t t_seen_cap = 1;
static const char *t_seen_defaults = "unset";
void syshost_diag_init(const SyshostDiagHost *h) {
    t_inits++;
    const char *v = h->setting ? h->setting(h->ctx, "LOG_HEAPS") : NULL;
    snprintf(t_seen, sizeof t_seen, "%s", v ? v : "(null)");
    t_seen_cap = h->size >= offsetof(SyshostDiagHost, stdalloc_cap_mb) + 4 ? h->stdalloc_cap_mb : 0, t_seen_defaults = h->defaults;
}
int syshost_diag_entry(uint32_t entry, const SyshostDiagCall *k, char *why, size_t n) { (void)entry, (void)k, (void)why, (void)n; t_entries++; return 0; }
void syshost_heaps_entry(uint32_t entry, const SyshostDiagCall *k) { (void)entry, (void)k; t_heaps++; }
void syshost_heaps_reset(void) {}
const char *NXRT_COMPAT_ENV_NAMED(const char *name) { (void)name; return NULL; }   // (no port settings: the environment)

int t_port_abort_calls;   // (binders/tests/t_diag_rows_port.c: the port's own hle_ of the AbortImpl name)
static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

int main(void) {
    static const char *const heaps[] = {
#define T_HN(id, sym) #sym,
        SYSHOST_HEAPS_NAMES(T_HN)
#undef T_HN
    };
    for (size_t i = 0; i < sizeof heaps / sizeof heaps[0]; i++) CHECK(nxrt_diag__symbol(heaps[i]) != NULL);
    CHECK(nxrt_diag__symbol("_ZN2nn4diag6detail9AbortImplEPKcS3_S3_i") == NULL);   // (diag names: generator bodies, not rows)
    CHECK(nxrt_diag__symbol("_ZN2nn2os5OtherEv") == NULL);
    Cpu c;
    memset(&c, 0, sizeof c);
    setenv("TPFX_LOG_HEAPS", "1", 1);
    nxrt_diag__symbol(heaps[0])(&c);                    // a heaps row: init once with the run-time prefix, then the entry
    CHECK(t_inits == 1 && t_heaps == 1 && !strcmp(t_seen, "1"));
    CHECK(t_seen_cap == 3072 && t_seen_defaults == NULL);   // the cap as a typed value, never an "X=v" defaults string
    hle__ZN2nn4diag6detail18OnAssertionFailureENS0_13AssertionTypeEPKcS4_S4_i(&c);   // the library body (weak, no port copy)
    CHECK(t_entries == 1 && t_inits == 1);
    hle__ZN2nn4diag6detail9AbortImplEPKcS3_S3_i(&c);    // the port's own strong copy wins
    CHECK(t_port_abort_calls == 1 && t_entries == 1);
    // no prefix: the plain name from the environment
    t_prefix = NULL;
    setenv("LOG_HEAPS", "2", 1);
    CHECK(!strcmp(nxrt_diag__setting(NULL, "LOG_HEAPS"), "2"));
    t_prefix = "";
    CHECK(!strcmp(nxrt_diag__setting(NULL, "LOG_HEAPS"), "2"));
    if (fails) { fprintf(stderr, "t_diag_rows: %d failure(s)\n", fails); return 1; }
    printf("t_diag_rows: ok\n");
    return 0;
}
