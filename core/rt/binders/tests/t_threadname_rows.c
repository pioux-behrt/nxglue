// nxglue_rt_threadname.h (the port entry's thread-name rows, shape sdk-rows-2 f) against the compat headers and
// libnxglue_rt, with a fake guest SDK (make binders-threadname): a row runs the SDK's own SetThreadName body, reads
// the name back with the SDK's GetThreadNamePointer, keeps the caller's registers, and names the host thread found by
// its creation argument or, failing that, by the TLS +0x1f8 word; a name the SDK does not define gets no row.
// SPDX-License-Identifier: MIT
#include "tk.h"   // (first: th.h sets _GNU_SOURCE)
#include "hle.h"
#include "kernel.h"
#include "nxglue_rt_threadname.h"

// ---- the fake guest SDK: SetThreadName / SetThreadNamePointer store the pointer in a table keyed by ThreadType,
// GetThreadNamePointer reads it back; nnosSetThreadNamePointer is not defined (its import keeps the guest binding)
enum { A_SET = 0x1000, A_PTR = 0x1010, A_GET = 0x1020 };
static struct { uint64_t tt, name; } t_names_tab[8];
static int t_sets, t_gets;
uint64_t loader_find_symbol(const char *name) {
    if (!strcmp(name, "_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc")) return A_SET;
    if (!strcmp(name, "_ZN2nn2os20SetThreadNamePointerEPNS0_10ThreadTypeEPKc")) return A_PTR;
    if (!strcmp(name, "_ZN2nn2os20GetThreadNamePointerEPKNS0_10ThreadTypeE")) return A_GET;
    return 0;
}
void guest_call(Cpu *c, uint64_t addr) {
    if (addr == A_SET || addr == A_PTR) {
        t_sets++;
        for (int i = 0; i < 8; i++)
            if (!t_names_tab[i].tt || t_names_tab[i].tt == c->x[0]) { t_names_tab[i].tt = c->x[0], t_names_tab[i].name = c->x[1]; break; }
    } else if (addr == A_GET) {
        t_gets++;
        uint64_t n = 0;
        for (int i = 0; i < 8; i++)
            if (t_names_tab[i].tt == c->x[0]) n = t_names_tab[i].name;
        c->x[0] = n;
    } else CHECK(0);
    for (int i = 1; i < 8; i++) c->x[i] = 0xDEAD0000u + (uint64_t)i;   // (a guest body clobbers what AAPCS lets it)
    c->x[30] = 0xBAD;
}

static void body_wait(TkThread *t) {   // waits, then reports its host thread name in t->arg (32 bytes)
    atomic_store(&t->flag, 1);
    CHECK(tk_wait_flag(&t->flag, 2, 3000));
    pthread_getname_np(pthread_self(), (char *)t->arg, 32);
}

static void t_lookup(void) {
    CHECK(nxrt_threadname__symbol("_ZN2nn2os13SetThreadNameEPNS0_10ThreadTypeEPKc") == nxrt_threadname__set);
    CHECK(nxrt_threadname__symbol("_ZN2nn2os20SetThreadNamePointerEPNS0_10ThreadTypeEPKc") == nxrt_threadname__ptr);
    CHECK(nxrt_threadname__symbol("nnosSetThreadNamePointer") == NULL);   // (the SDK does not define it here)
    CHECK(nxrt_threadname__symbol("_ZN2nn2os20GetThreadNamePointerEPKNS0_10ThreadTypeE") == NULL);   // (no row: read only)
    CHECK(nxrt_threadname__symbol("_ZN2nn2os5OtherEv") == NULL);
}

static void t_rows_name_threads(void) {
    tk_boot(0);
    static char na[32], nb[32];
    TkThread a = {0}, b = {0};
    a.arg = na, b.arg = nb;
    tk_start(&a, body_wait, 33, 1);
    tk_start(&b, body_wait, 33, 1);
    CHECK(tk_wait_flag(&a.flag, 1, 3000) && tk_wait_flag(&b.flag, 1, 3000));
    Cpu c;
    memset(&c, 0, sizeof c);
    // by the creation argument: the SDK passes its ThreadType as the thread's argument
    static const char n1[] = "RowWorker", n2[] = "RowByTls";
    c.x[0] = (uint64_t)(uintptr_t)&a, c.x[1] = (uint64_t)(uintptr_t)n1, c.x[2] = 7, c.x[30] = 0x1234;
    nxrt_threadname__set(&c);
    CHECK_EQ(t_sets, 1);
    CHECK_EQ(t_gets, 1);
    CHECK_EQ(c.x[2], 0xDEAD0002u);    // (the SDK body's own result registers stand)
    CHECK_EQ(c.x[30], 0x1234);        // the caller's return address
    // by the TLS word: a ThreadType that is no thread's argument (the main thread's)
    uint64_t tt = b.tls;
    memcpy(nxrt_g2h(b.tls + 0x1f8), &tt, 8);
    c.x[0] = tt, c.x[1] = (uint64_t)(uintptr_t)n2, c.x[30] = 0x5678;
    nxrt_threadname__ptr(&c);
    CHECK_EQ(c.x[30], 0x5678);
    // an unknown ThreadType: the SDK body runs, no thread is named
    c.x[0] = 0x4242, c.x[1] = (uint64_t)(uintptr_t)"Nobody";
    nxrt_threadname__set(&c);
    CHECK_EQ(t_sets, 3);
    atomic_store(&a.flag, 2), atomic_store(&b.flag, 2);
    CHECK(tk_wait_done(&a, 3000) && tk_wait_done(&b, 3000));
    CHECK_STR(na, "RowWorker");   // (the unknown ThreadType named nobody)
    CHECK_STR(nb, "RowByTls");
    tk_stop_all();
}

static const th_case cases[] = {
    TH_CASE(t_lookup, "shape sdk-rows-2 f"),
    TH_CASE(t_rows_name_threads, "shape sdk-rows-2 f, CONTRACTS 5 names"),
};
TH_MAIN(cases)
