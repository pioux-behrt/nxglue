// The 32-bit loader (src/loader/elf32.c) on synthetic ELF32 modules (tests/tools/nsogen.h bits32): REL with the addend
// in place, SysV and GNU hash counts, RELR, the binding order, RTLD_INTERPOSE, the A32 boot entry names. The window is
// mapped below 4 GB (32-bit guest addresses). No game file is used. SPDX-License-Identifier: MIT
#include "tk.h"
#include <sys/stat.h>
#include "tools/nsogen.h"

#define MAIN_BASE G(0)
#define SDK_BASE  G(0x2000000)
static char dir[800], pth[900];
static const char *in_dir(const char *name) { snprintf(pth, sizeof pth, "%s/%s", dir, name); return pth; }
static uint32_t slot(uint64_t base, int i) { uint32_t v; memcpy(&v, nxrt_g2h(base + GEN_SLOT(i)), 4); return v; }
static uint64_t host_sym(const char *name) { return !strcmp(name, "hostfn") || !strcmp(name, "both") ? W->layout.hle_base + (name[0] == 'h' ? 0x10 : 0x20) : 0; }

// The test window below 4 GB, mapped once before the first world (nxrt_test_world keeps a mapped base).
static bool low_window(void) {
    if (W->base) return true;
    for (uint64_t hint = 0x40000000ull; hint + NXRT_TEST_WINDOW <= 0x100000000ull; hint += 0x20000000ull) {
        void *p = mmap((void *)(uintptr_t)hint, NXRT_TEST_WINDOW, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) continue;
        if ((uint64_t)(uintptr_t)p + NXRT_TEST_WINDOW <= 0x100000000ull) { W->base = p; return true; }
        munmap(p, NXRT_TEST_WINDOW);
    }
    return false;
}

// main: SysV hash. 1 bar (import), 2 hostfn (import), 3 weakmiss (weak import), 4 missing (import), 5 both (import),
// 6 foo (func 0x100), 7 dup (func 0x200), 8 start (func 0x300).
static GMod gen_main(void) {
    GMod g = {.nsym = 8, .bits32 = true, .id = {1, 2, 3, 4, 5, 6, 7, 8}};
    g.sym[0] = (GSym){"bar", 0, G_GLOBAL, 1, 0, 0};
    g.sym[1] = (GSym){"hostfn", 0, G_GLOBAL, 1, 0, 0};
    g.sym[2] = (GSym){"weakmiss", 0, G_WEAK, 1, 0, 0};
    g.sym[3] = (GSym){"missing", 0, G_GLOBAL, 1, 0, 0};
    g.sym[4] = (GSym){"both", 0, G_GLOBAL, 1, 0, 0};
    g.sym[5] = (GSym){"foo", 0x100, G_GLOBAL, 1, 1, 0};
    g.sym[6] = (GSym){"dup", 0x200, G_GLOBAL, 1, 1, 0};
    g.sym[7] = (GSym){"_ZN2nn4init5StartEjjPFvvES2_S2_", 0x300, G_GLOBAL, 1, 1, 0};
    g.nrel = 8;
    g.rel[0] = (GRel){G32_JUMP_SLOT, 0, 1, 0x5555, true};   // bar -> sdk (the PLT word in place is not an addend)
    g.rel[1] = (GRel){G32_JUMP_SLOT, 1, 2, 0, true};        // hostfn -> host
    g.rel[2] = (GRel){G32_GLOB_DAT, 2, 3, 0, false};        // weakmiss -> 0
    g.rel[3] = (GRel){G32_JUMP_SLOT, 3, 4, 0, true};        // missing -> stub
    g.rel[4] = (GRel){G32_GLOB_DAT, 4, 5, 0, false};        // both -> host (wins over sdk's definition)
    g.rel[5] = (GRel){G32_RELATIVE, 5, 0, 0x123, false};    // B + A in place
    g.rel[6] = (GRel){G32_ABS32, 6, 6, 8, false};           // foo + 8 in place
    g.rel[7] = (GRel){G32_GLOB_DAT, 7, 7, 0, false};        // own dup
    return g;
}
// sdk: GNU hash only, LZ4, RELR. 1 foo (import), 2 bar (func 0x400), 3 both (func 0x500), 4 dup (func 0x600).
static GMod gen_sdk(void) {
    GMod g = {.nsym = 4, .bits32 = true, .gnu = true, .lz4 = true, .id = {9, 9, 9, 9, 9, 9, 9, 9}};
    g.sym[0] = (GSym){"foo", 0, G_GLOBAL, 1, 0, 0};
    g.sym[1] = (GSym){"bar", 0x400, G_GLOBAL, 1, 1, 0};
    g.sym[2] = (GSym){"both", 0x500, G_GLOBAL, 1, 1, 0};
    g.sym[3] = (GSym){"dup", 0x600, G_GLOBAL, 1, 1, 0};
    g.nrel = 2;
    g.rel[0] = (GRel){G32_GLOB_DAT, 0, 1, 0, false};        // foo -> main
    g.rel[1] = (GRel){G32_GLOB_DAT, 1, 4, 0, false};        // its own dup (main's with RTLD_INTERPOSE)
    g.nrelr = 3;
    g.relr[0] = 8; g.relr[1] = 9; g.relr[2] = 12;
    g.slot_init[8] = 0x10; g.slot_init[9] = 0x20; g.slot_init[10] = 0x77; g.slot_init[12] = 0x30;
    return g;
}

static NxrtModuleSpec specv[2];
static const NxrtBuildId builds[] = {{{1, 2, 3, 4, 5, 6, 7, 8}, "1.0.0", 0, 100}};
static void world(uint32_t flags) {
    CHECK(low_window());
    tk_world(flags);
    W->profile.guest_bits = 32;
    W->layout.addr_bits = W->profile.layout.addr_bits = 32;
    snprintf(dir, sizeof dir, "%s", th_tmpdir());
    specv[0] = (NxrtModuleSpec){"main", MAIN_BASE, 0, 0};
    specv[1] = (NxrtModuleSpec){"sdk", SDK_BASE, 0, 0};
    W->profile.modules = specv; W->profile.nmodules = 2;
    W->profile.builds = builds; W->profile.nbuilds = 1;
    W->host_symbol = host_sym;
}
static void write_pair(void) {
    GMod m = gen_main(), s = gen_sdk();
    CHECK(gen_write(&m, in_dir("main")));
    CHECK(gen_write(&s, in_dir("sdk")));
}

static void t_load_and_bind32(void) {
    world(0);
    tk_init();
    write_pair();
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    uint32_t n;
    const NxrtModule *m = nxrt_modules(&n);
    CHECK_EQ(n, 2);
    CHECK(MAIN_BASE + 0x8000 <= 0x100000000ull);
    CHECK_EQ(m[0].nsyms, 9);                              // SysV hash: nchain
    CHECK_EQ(m[1].nsyms, 5);                              // GNU hash (4-byte bloom words): the end of the last chain
    CHECK_EQ(m[0].init_array, MAIN_BASE + 0x3100); CHECK_EQ(m[0].init_array_sz, 16);
    CHECK(nxrt_build() == &builds[0]);
    CHECK(!memcmp(nxrt_g2h(SDK_BASE + 0x40), nxrt_g2h(MAIN_BASE + 0x40), 0xFC0));   // LZ4 text == stored text
    CHECK_EQ(nxrt_symbol("foo"), MAIN_BASE + 0x100);
    CHECK_EQ(nxrt_symbol("bar"), SDK_BASE + 0x400);
    CHECK_EQ(nxrt_symbol("dup"), MAIN_BASE + 0x200);      // the first module in lookup order wins
    uint64_t off = 99;
    CHECK_STR(nxrt_symbol_at(MAIN_BASE + 0x104, &off), "foo"); CHECK_EQ(off, 4);
    CHECK_STR(nxrt_symbol_at(SDK_BASE + 0x604, &off), "dup"); CHECK_EQ(off, 4);
    // binding order: host implementation, guest definition, weak zero, logged stub
    CHECK_EQ(slot(MAIN_BASE, 0), (uint32_t)(SDK_BASE + 0x400));
    CHECK_EQ(slot(MAIN_BASE, 1), (uint32_t)(W->layout.hle_base + 0x10));
    CHECK_EQ(slot(MAIN_BASE, 2), 0);
    CHECK(slot(MAIN_BASE, 3) >= (uint32_t)(W->layout.hle_base + 0x80000));
    CHECK_STR(W->last_stub, "missing"); CHECK_EQ(W->stubs, 1);
    CHECK_EQ(slot(MAIN_BASE, 4), (uint32_t)(W->layout.hle_base + 0x20));
    CHECK_EQ(slot(MAIN_BASE, 5), (uint32_t)(MAIN_BASE + 0x123));              // RELATIVE: B + A in place
    CHECK_EQ(slot(MAIN_BASE, 6), (uint32_t)(MAIN_BASE + 0x108));              // ABS32: S + A in place
    CHECK_EQ(slot(MAIN_BASE, 7), (uint32_t)(MAIN_BASE + 0x200));
    CHECK_EQ(slot(SDK_BASE, 0), (uint32_t)(MAIN_BASE + 0x100));
    CHECK_EQ(slot(SDK_BASE, 1), (uint32_t)(SDK_BASE + 0x600));                // own dup (no interposition by default)
    CHECK_EQ(slot(SDK_BASE, 8), (uint32_t)(SDK_BASE + 0x10));                 // RELR: address word
    CHECK_EQ(slot(SDK_BASE, 9), (uint32_t)(SDK_BASE + 0x20));                 // RELR: bitmap
    CHECK_EQ(slot(SDK_BASE, 10), 0x77);                                       // not in the bitmap
    CHECK_EQ(slot(SDK_BASE, 12), (uint32_t)(SDK_BASE + 0x30));
    CHECK(strstr(W->log, "3 RELR relocations") != NULL);
    CHECK(strstr(W->log, "(gnu hash)") != NULL);
    CHECK(strstr(W->log, "relocated main  (3 imports bound to the host)") != NULL);
    // a reboot: reset, wipe, load again
    nxrt_reset();
    CHECK(nxrt_test_reset_guest(W, W->layout.guest_lo, W->layout.guest_hi));
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    CHECK_EQ(slot(MAIN_BASE, 5), (uint32_t)(MAIN_BASE + 0x123));
    nxrt_shutdown();
}

static void t_interpose32(void) {
    world(NXRT_F_RTLD_INTERPOSE);
    tk_init();
    write_pair();
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    CHECK_EQ(slot(SDK_BASE, 1), (uint32_t)(MAIN_BASE + 0x200));               // sdk's own dup -> main's (rtld order)
    CHECK_EQ(slot(MAIN_BASE, 7), (uint32_t)(MAIN_BASE + 0x200));
    CHECK(strstr(W->log, "sdk: 1 own-name relocations bound to an earlier module") != NULL);
    nxrt_shutdown();
}

static void t_bad32(void) {
    world(0);
    tk_init();
    GMod m = gen_main(), s = gen_sdk();
    m.rel[7].type = 3;                                                          // R_ARM_REL32: not a dynamic type here
    CHECK(gen_write(&m, in_dir("main")));
    CHECK(gen_write(&s, in_dir("sdk")));
    CHECK_EQ(nxrt_load(dir), NXRT_E_FORMAT);
    CHECK(strstr(W->log, "relocation type 3 is not supported") != NULL);
    uint32_t n;
    CHECK(nxrt_modules(&n) && n == 0);
    nxrt_shutdown();
}

// The boot finds the 32-bit start function (mangled with j, not m) and runs it with the 5-argument form.
static _Atomic int entered;
static uint64_t seen0;
static void guest_main(NxrtTestCtx *c) { seen0 = c->x[0]; atomic_store(&entered, 1); }
static void t_boot32(void) {
    world(0);
    W->guest_entry = guest_main;
    tk_init();
    char exefs[700];
    snprintf(exefs, sizeof exefs, "%s/exefs", th_tmpdir());
    CHECK_EQ(mkdir(exefs, 0755), 0);
    snprintf(dir, sizeof dir, "%s", exefs);
    write_pair();
    CHECK_EQ(nxrt_boot(th_tmpdir()), NXRT_OK);
    CHECK(tk_wait_flag(&entered, 1, 3000));
    CHECK_EQ(W->entry_nargs, 5);
    CHECK_EQ(seen0, W->entry_handle);
    nxrt_teardown(NULL);
    nxrt_shutdown();
}

static const th_case cases[] = {
    TH_CASE(t_load_and_bind32, "CONTRACTS 4 (32-bit)"),
    TH_CASE(t_interpose32, "CONTRACTS 3 NXRT_F_RTLD_INTERPOSE (32-bit)"),
    TH_CASE(t_bad32, "CONTRACTS 4 formats (32-bit)"),
    TH_CASE(t_boot32, "CONTRACTS 8 boot (32-bit entry)"),
};
TH_MAIN(cases)
