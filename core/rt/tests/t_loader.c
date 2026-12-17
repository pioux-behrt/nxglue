// The loader on synthetic modules (tests/tools/nsogen.h), boot, mods, the game code library's refusals.
// SPDX-License-Identifier: MIT
#include "tk.h"
#include <sys/stat.h>
#include "tools/nsogen.h"

#define MAIN_BASE G(0)
#define SUB_BASE  G(0x1000000)
#define SDK_BASE  G(0x2000000)
static char dir[800], pth[900];
static const char *in_dir(const char *name) { snprintf(pth, sizeof pth, "%s/%s", dir, name); return pth; }
static uint64_t slot(uint64_t base, int i) { uint64_t v; memcpy(&v, nxrt_g2h(base + GEN_SLOT(i)), 8); return v; }

static uint64_t host_sym(const char *name) { return !strcmp(name, "hostfn") || !strcmp(name, "both") ? W->layout.hle_base + (name[0] == 'h' ? 0x10 : 0x20) : 0; }

// main: SysV hash, stored. Symbols: 1 bar (import), 2 hostfn (import), 3 weakmiss (weak import), 4 missing (import),
// 5 both (import), 6 foo (func 0x100), 7 dup (func 0x200), 8 start (func 0x300), 9 data1 (object 0x3300).
static GMod gen_main(void) {
    GMod g = {.nsym = 9, .id = {1, 2, 3, 4, 5, 6, 7, 8}};
    g.sym[0] = (GSym){"bar", 0, G_GLOBAL, 1, 0, 0};
    g.sym[1] = (GSym){"hostfn", 0, G_GLOBAL, 1, 0, 0};
    g.sym[2] = (GSym){"weakmiss", 0, G_WEAK, 1, 0, 0};
    g.sym[3] = (GSym){"missing", 0, G_GLOBAL, 1, 0, 0};
    g.sym[4] = (GSym){"both", 0, G_GLOBAL, 1, 0, 0};
    g.sym[5] = (GSym){"foo", 0x100, G_GLOBAL, 1, 1, 0};
    g.sym[6] = (GSym){"dup", 0x200, G_GLOBAL, 1, 1, 0};
    g.sym[7] = (GSym){"start", 0x300, G_GLOBAL, 1, 1, 0};
    g.sym[8] = (GSym){"data1", 0x3300, G_GLOBAL, 0, 1, 0};
    g.nrel = 7;
    g.rel[0] = (GRel){G_JUMP_SLOT, 0, 1, 0, true};     // bar -> sdk
    g.rel[1] = (GRel){G_JUMP_SLOT, 1, 2, 0, true};     // hostfn -> host
    g.rel[2] = (GRel){G_GLOB_DAT, 2, 3, 0, false};     // weakmiss -> 0
    g.rel[3] = (GRel){G_JUMP_SLOT, 3, 4, 0, true};     // missing -> stub
    g.rel[4] = (GRel){G_GLOB_DAT, 4, 5, 0, false};     // both -> host (wins over sdk's definition)
    g.rel[5] = (GRel){G_RELATIVE, 5, 0, 0x123, false};
    g.rel[6] = (GRel){G_ABS64, 6, 6, 8, false};        // foo + 8
    return g;
}
// sdk: GNU hash only, LZ4, RELR. Symbols: 1 foo (import), 2 bar (func 0x400), 3 both (func 0x500), 4 dup (func 0x600).
static GMod gen_sdk(void) {
    GMod g = {.nsym = 4, .gnu = true, .lz4 = true, .id = {9, 9, 9, 9, 9, 9, 9, 9}};
    g.sym[0] = (GSym){"foo", 0, G_GLOBAL, 1, 0, 0};
    g.sym[1] = (GSym){"bar", 0x400, G_GLOBAL, 1, 1, 0};
    g.sym[2] = (GSym){"both", 0x500, G_GLOBAL, 1, 1, 0};
    g.sym[3] = (GSym){"dup", 0x600, G_GLOBAL, 1, 1, 0};
    g.nrel = 2;
    g.rel[0] = (GRel){G_GLOB_DAT, 0, 1, 0, false};     // foo -> main
    g.rel[1] = (GRel){G_GLOB_DAT, 1, 4, 0, false};     // its own dup
    g.nrelr = 3;
    g.relr[0] = 8; g.relr[1] = 9; g.relr[2] = 12;
    g.slot_init[8] = 0x10; g.slot_init[9] = 0x20; g.slot_init[10] = 0x77; g.slot_init[12] = 0x30;
    return g;
}

static const NxrtModuleSpec specs[] = {{"main", 0, 0, 0}, {"subsdk0", 0, NXRT_MODSPEC_OPTIONAL, 0}, {"sdk", 0, 0, 0}};
static NxrtModuleSpec specv[3];
static const NxrtBuildId builds[] = {{{1, 2, 3, 4, 5, 6, 7, 8}, "1.0.0", 0, 100}, {{9, 9, 9, 9, 9, 9, 9, 9}, "9.9.9-dev", NXRT_BUILD_DEV, 200}};
static void world(uint32_t flags) {
    tk_world(flags);
    snprintf(dir, sizeof dir, "%s", th_tmpdir());
    memcpy(specv, specs, sizeof specv);
    specv[0].base = MAIN_BASE; specv[1].base = SUB_BASE; specv[2].base = SDK_BASE;
    W->profile.modules = specv; W->profile.nmodules = 3;
    W->profile.builds = builds; W->profile.nbuilds = 2;
    W->host_symbol = host_sym;
}
static void write_pair(void) {
    GMod m = gen_main(), s = gen_sdk();
    CHECK(gen_write(&m, in_dir("main")));
    CHECK(gen_write(&s, in_dir("sdk")));
}

static void t_load_and_bind(void) {
    world(0);
    tk_init();
    write_pair();
    CHECK(nxrt_peek_build(in_dir("main")) == &builds[0]);
    CHECK(nxrt_peek_build(in_dir("sdk")) == NULL);        // a dev build: unknown without the knob
    CHECK(nxrt_peek_build(in_dir("nothing")) == NULL);
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    uint32_t n;
    const NxrtModule *m = nxrt_modules(&n);
    CHECK_EQ(n, 2);                                       // the optional module is missing: skipped
    CHECK_STR(m[0].name, "main"); CHECK_STR(m[1].name, "sdk");
    CHECK(nxrt_module("sdk") == &m[1] && nxrt_module("subsdk0") == NULL);
    CHECK_EQ(m[0].base, MAIN_BASE); CHECK_EQ(m[0].bytes, 0x8000);
    CHECK(m[0].text_off == 0 && m[0].ro_off == 0x1000 && m[0].data_off == 0x3000 && m[0].data_size == 0x2000);
    CHECK_EQ(m[0].nsyms, 10);                             // SysV hash: nchain
    CHECK_EQ(m[1].nsyms, 5);                              // GNU hash only: the end of the last chain
    CHECK_EQ(m[0].init_array, MAIN_BASE + 0x3100); CHECK_EQ(m[0].init_array_sz, 16);
    CHECK(nxrt_build() == &builds[0]);
    CHECK(!memcmp(nxrt_g2h(SDK_BASE + 0x40), nxrt_g2h(MAIN_BASE + 0x40), 0xFC0));   // LZ4 text == stored text
    // symbols: the first module in lookup order wins
    CHECK_EQ(nxrt_symbol("foo"), MAIN_BASE + 0x100);
    CHECK_EQ(nxrt_symbol("bar"), SDK_BASE + 0x400);
    CHECK_EQ(nxrt_symbol("dup"), MAIN_BASE + 0x200);
    CHECK_EQ(nxrt_symbol("nope"), 0);
    uint64_t off = 99;
    CHECK_STR(nxrt_symbol_at(MAIN_BASE + 0x104, &off), "foo"); CHECK_EQ(off, 4);
    CHECK_STR(nxrt_symbol_at(MAIN_BASE + 0x2FF, &off), "dup"); CHECK_EQ(off, 0xFF);
    CHECK_STR(nxrt_symbol_at(SDK_BASE + 0x7000, &off), "dup");            // the last function of that module
    CHECK(nxrt_symbol_at(MAIN_BASE + 0x50, &off) == NULL);                // before the first function
    CHECK(nxrt_symbol_at(SUB_BASE, &off) == NULL);                        // in no module
    // binding order of imports: host implementation, guest definition, weak zero, logged stub
    CHECK_EQ(slot(MAIN_BASE, 0), SDK_BASE + 0x400);
    CHECK_EQ(slot(MAIN_BASE, 1), W->layout.hle_base + 0x10);
    CHECK_EQ(slot(MAIN_BASE, 2), 0);
    CHECK(slot(MAIN_BASE, 3) >= W->layout.hle_base + 0x80000);
    CHECK_STR(W->last_stub, "missing"); CHECK_EQ(W->stubs, 1);
    CHECK_EQ(slot(MAIN_BASE, 4), W->layout.hle_base + 0x20);              // "both": the host wins over sdk's
    CHECK_EQ(slot(MAIN_BASE, 5), MAIN_BASE + 0x123);                      // RELATIVE
    CHECK_EQ(slot(MAIN_BASE, 6), MAIN_BASE + 0x108);                      // ABS64 + addend
    CHECK_EQ(slot(SDK_BASE, 0), MAIN_BASE + 0x100);
    CHECK_EQ(slot(SDK_BASE, 1), SDK_BASE + 0x600);                        // its own dup (no interposition by default)
    CHECK_EQ(slot(SDK_BASE, 8), SDK_BASE + 0x10);                         // RELR: address word
    CHECK_EQ(slot(SDK_BASE, 9), SDK_BASE + 0x20);                         // RELR: bitmap
    CHECK_EQ(slot(SDK_BASE, 10), 0x77);                                   // not in the bitmap
    CHECK_EQ(slot(SDK_BASE, 12), SDK_BASE + 0x30);
    CHECK(strstr(W->log, "3 RELR relocations") != NULL);
    CHECK(strstr(W->log, "(gnu hash)") != NULL);
    CHECK_EQ(nxrt_load(dir), NXRT_E_STATE);                               // loaded already
    // a reboot: reset, the host wipes the window, load again
    nxrt_reset();
    CHECK(nxrt_modules(&n) && n == 0 && nxrt_symbol("foo") == 0 && nxrt_build() == NULL);
    CHECK(nxrt_test_reset_guest(W, W->layout.guest_lo, W->layout.guest_hi));
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    CHECK_EQ(slot(SDK_BASE, 9), SDK_BASE + 0x20);
    CHECK_EQ(nxrt_symbol("bar"), SDK_BASE + 0x400);
}

static void t_dev_build_knob(void) {
    world(0);
    nxrt_test_knob("NXGLUE_DEBUG_TEST:dev_versions", "1");
    tk_init();
    write_pair();
    CHECK(nxrt_peek_build(in_dir("sdk")) == &builds[1]);
}

// NXRT_F_RTLD_INTERPOSE: a module's own defined global name binds through the global lookup (an earlier module's
// definition wins), unless the module is linked symbolic.
static void t_interpose(void) {
    world(NXRT_F_RTLD_INTERPOSE);
    tk_init();
    write_pair();
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    CHECK_EQ(slot(SDK_BASE, 1), MAIN_BASE + 0x200);                       // main's dup
    CHECK_EQ(slot(MAIN_BASE, 6), MAIN_BASE + 0x108);                      // main's own foo stays its own
    CHECK(strstr(W->log, "sdk: 1 own-name relocations bound to an earlier module") != NULL);
    nxrt_reset();
    GMod s = gen_sdk();
    s.symbolic = true;
    CHECK(gen_write(&s, in_dir("sdk")));
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    CHECK_EQ(slot(SDK_BASE, 1), SDK_BASE + 0x600);
}

// Optional modules: loaded when present; ONLY_IF_LIFTED: not when the game code has no such module.
static int lifted(const char *name) { return strcmp(name, "subsdk0") != 0; }
static void t_optional_modules(void) {
    world(0);
    tk_init();
    write_pair();
    GMod sub = gen_sdk();
    sub.lz4 = false;
    CHECK(gen_write(&sub, in_dir("subsdk0")));
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    uint32_t n;
    nxrt_modules(&n);
    CHECK_EQ(n, 3);
    CHECK_EQ(nxrt_symbol("bar"), SUB_BASE + 0x400);                       // lookup order: main, subsdk0, sdk
    CHECK_EQ(slot(MAIN_BASE, 0), SUB_BASE + 0x400);
    CHECK(strstr(W->log, "guest-bound import relocations by module: subsdk0 1") != NULL);
    nxrt_shutdown();
    world(0);
    specv[1].flags = NXRT_MODSPEC_ONLY_IF_LIFTED;
    W->module_lifted = lifted;
    W->host.module_lifted = nxrt_test_module_lifted;
    tk_init();
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    nxrt_modules(&n);
    CHECK_EQ(n, 2);
    CHECK_EQ(slot(MAIN_BASE, 0), SDK_BASE + 0x400);
    CHECK(strstr(W->log, "subsdk0 not in the game code") != NULL);
}

static void t_bad_files(void) {
    world(0);
    tk_init();
    CHECK_EQ(nxrt_load(dir), NXRT_E_IO);                                  // no main
    GMod m = gen_main(), s = gen_sdk();
    CHECK(gen_write(&m, in_dir("main")));
    s.bad_lz4 = true;
    CHECK(gen_write(&s, in_dir("sdk")));
    CHECK_EQ(nxrt_load(dir), NXRT_E_FORMAT);                              // a segment that does not inflate to its size
    uint32_t n;
    nxrt_modules(&n);
    CHECK_EQ(n, 0);                                                       // nothing half-loaded
    s.bad_lz4 = false; s.no_mod0 = true;
    CHECK(gen_write(&s, in_dir("sdk")));
    CHECK_EQ(nxrt_load(dir), NXRT_E_FORMAT);
    FILE *f = fopen(in_dir("sdk"), "wb");
    fwrite("NSO0 and then nothing", 1, 21, f);
    fclose(f);
    CHECK_EQ(nxrt_load(dir), NXRT_E_FORMAT);                              // truncated
    f = fopen(in_dir("sdk"), "wb");
    static uint8_t junk[0x200];
    memcpy(junk, "NSO0", 4);
    memset(junk + 0x10, 0xFF, 0x30);                                      // segment offsets far outside the file
    fwrite(junk, 1, sizeof junk, f);
    fclose(f);
    CHECK_EQ(nxrt_load(dir), NXRT_E_FORMAT);
    specv[0].base = W->layout.guest_hi - 0x2000;                          // a base that does not fit the window
    CHECK_EQ(nxrt_load(dir), NXRT_E_FORMAT);
}

// nxrt_boot: modules, memory map, main.npdm, the entry symbol, the main thread with the port's arguments.
static _Atomic int entered;
static uint64_t seen[5], seen_prio, seen_sysres;
static void guest_main(NxrtTestCtx *c) {
    uint64_t x[8];
    memcpy(seen, c->x, sizeof seen);
    nxrt_test_svc(x, 0x0C, 0, PSEUDO, 0, 0, 0, 0);
    seen_prio = x[1];
    nxrt_test_svc(x, 0x29, 0, 16, 0, 0, 0, 0);
    seen_sysres = x[1];
    char n[32];
    pthread_getname_np(pthread_self(), n, sizeof n);
    CHECK_STR(n, "g-main");
    atomic_store(&entered, 1);
}
static void t_boot(void) {
    world(0);
    W->profile.entry_symbol = "start";
    W->profile.entry_nargs = 5;
    W->guest_entry = guest_main;
    tk_init();
    char exefs[700];
    snprintf(exefs, sizeof exefs, "%s/exefs", th_tmpdir());
    CHECK_EQ(mkdir(exefs, 0755), 0);
    snprintf(dir, sizeof dir, "%s", exefs);
    write_pair();
    uint8_t npdm[0x120] = {0};
    memcpy(npdm, "META", 4);
    npdm[0xE] = 40;
    gen_w32(npdm + 0x14, 0x1234000);
    gen_w32(npdm + 0x1C, 0x20000);
    gen_w32(npdm + 0x70, 0x100);
    memcpy(npdm + 0x100, "ACI0", 4);
    gen_w64(npdm + 0x110, 0x0100000000002222ull);                         // not the profile's id: logged, not fatal
    FILE *f = fopen(in_dir("main.npdm"), "wb");
    fwrite(npdm, 1, sizeof npdm, f);
    fclose(f);
    CHECK_EQ(nxrt_boot(th_tmpdir()), NXRT_OK);
    CHECK(tk_wait_flag(&entered, 1, 3000));
    CHECK_EQ(seen[0], W->entry_handle); CHECK_EQ(W->entry_handle, 0x101);
    CHECK(seen[1] == 0x1001 && seen[2] == 0x1002 && seen[3] == 0x1003 && seen[4] == 0x1004);
    CHECK_EQ(W->entry_nargs, 5);
    CHECK_EQ(seen_prio, 40);
    CHECK_EQ(seen_sysres, 0x1234000);
    for (int s = 1; s <= 4; s++) CHECK_EQ(W->boot_stages[s], 1);
    CHECK(strstr(W->log, "main thread: prio 40, stack 0x20000") != NULL);
    CHECK(strstr(W->log, "program id 0100000000002222 is not the profile's title id") != NULL);
    CHECK(strstr(W->log, "game: version 1.0.0") != NULL);
    // the memory map a boot starts with: text r-x, rodata r--, data rw-, TLS, the main stack
    uint64_t info[5], x[8];
    nxrt_test_svc(x, 0x06, (uint64_t)(uintptr_t)info, 0, MAIN_BASE + 0x10, 0, 0, 0);
    CHECK(info[0] == MAIN_BASE && info[1] == 0x1000 && info[2] == 3 && info[3] == 5);
    nxrt_test_svc(x, 0x06, (uint64_t)(uintptr_t)info, 0, MAIN_BASE + 0x1800, 0, 0, 0);
    CHECK(info[1] == 0x2000 && info[2] == 3 && info[3] == 1);
    nxrt_test_svc(x, 0x06, (uint64_t)(uintptr_t)info, 0, SDK_BASE + 0x3000, 0, 0, 0);
    CHECK(info[1] == 0x5000 && info[2] == 4 && info[3] == 3);
    nxrt_test_svc(x, 0x06, (uint64_t)(uintptr_t)info, 0, W->layout.tls_base, 0, 0, 0);
    CHECK(info[1] == W->layout.tls_size && info[2] == 0xC);
    nxrt_test_svc(x, 0x06, (uint64_t)(uintptr_t)info, 0, W->layout.stack_base + W->layout.stack_size - 8, 0, 0, 0);
    CHECK(info[1] == 0x20000 && info[2] == 0xB);
    nxrt_teardown(NULL);
    CHECK_EQ(tk_stats().boots, 1);
    atomic_store(&entered, 0);
    CHECK_EQ(nxrt_boot(th_tmpdir()), NXRT_OK);                            // and again, in place
    CHECK(tk_wait_flag(&entered, 1, 3000));
    nxrt_teardown(NULL);
    W->profile.entry_symbol = NULL;                                       // (the copy inside the library is what counts)
    nxrt_shutdown();
    world(0);
    tk_init();
    CHECK_EQ(nxrt_boot(th_tmpdir()), NXRT_E_NOT_FOUND);                   // no SDK start function in these modules
}

// Mods: folders under mods/ of the working directory; another title's folder is skipped.
static void touch(const char *p) { FILE *f = fopen(p, "wb"); CHECK(f != NULL); fputs("x", f); fclose(f); }
static void t_mods(void) {
    world(0);
    W->profile.title_id = 0x0100ABCD00001000ull;
    W->mods_off = "Zed/romfs";
    tk_init();
    CHECK_EQ(chdir(th_tmpdir()), 0);
    CHECK_EQ(system("mkdir -p mods/Alpha/romfs/Data mods/Zed/romfs mods/Zed/exefs mods/contents/0100ABCD00001000/Beta/romfs "
                    "mods/contents/0100FFFF00009999/Other/romfs mods/Patch/exefs"), 0);
    touch("mods/Alpha/romfs/Data/a.bin"); touch("mods/Alpha/romfs/both.bin");
    touch("mods/contents/0100ABCD00001000/Beta/romfs/both.bin"); touch("mods/contents/0100ABCD00001000/Beta/romfs/b.bin");
    touch("mods/Zed/romfs/z.bin"); touch("mods/Zed/exefs/main.ips"); touch("mods/Patch/exefs/p.ips");
    touch("mods/contents/0100FFFF00009999/Other/romfs/o.bin");
    CHECK_EQ(nxrt_mods_count(), 4);                                       // Alpha, Beta, Patch, Zed (by name)
    const NxrtModInfo *a = nxrt_mods_get(0), *b = nxrt_mods_get(1), *p = nxrt_mods_get(2), *z = nxrt_mods_get(3);
    CHECK_STR(a->name, "Alpha"); CHECK_STR(b->name, "Beta"); CHECK_STR(p->name, "Patch"); CHECK_STR(z->name, "Zed");
    CHECK(a->on && a->romfs && !a->code && a->files == 2);
    CHECK(!p->romfs && p->code);                                          // code patches only: listed, never applied
    CHECK(!z->on && z->romfs && z->code);                                 // switched off in the host's settings
    CHECK(nxrt_mods_get(4) == NULL);
    NxrtModFile *v;
    int n = nxrt_mods_files(&v);
    CHECK_EQ(n, 3);                                                       // a.bin, b.bin, both.bin (Alpha's: first in the list)
    NxrtModFile *both = nxrt_mods_find(v, n, "BOTH.BIN");                 // case-insensitive
    CHECK(both != NULL && both->mod == 0);
    CHECK(nxrt_mods_find(v, n, "z.bin") == NULL);
    CHECK_EQ(nxrt_mods_get(1)->shadowed, 1);
    CHECK_EQ(nxrt_mods_applied(), 2);
    nxrt_mods_tally(0, NXRT_MOD_REPLACED); nxrt_mods_tally(0, NXRT_MOD_ADDED); nxrt_mods_tally(1, NXRT_MOD_SKIPPED);
    CHECK(nxrt_mods_get(0)->replaced == 1 && nxrt_mods_get(0)->added == 1 && nxrt_mods_get(1)->skipped == 1);
    nxrt_mods_files_free(v, n);
    CHECK(!nxrt_mods_changed());
    nxrt_mods_set_on(3, true);
    CHECK(nxrt_mods_changed());
    CHECK_STR(W->mod_set_id, "Zed/romfs"); CHECK_EQ(W->mod_set_off, 0);
    char url[1200];
    CHECK(nxrt_mods_dir_url(url, sizeof url));
    CHECK(!strncmp(url, "file:///", 8) && strstr(url, "/mods") != NULL);
    CHECK_EQ(chdir("/"), 0);
}

// The game code library: refusals (a library that loads needs a generated one; the ports' smokes cover that).
static void t_gamelib_refusals(void) {
    world(0);
    W->profile.gamelib_name = "game_code.so";
    W->profile.gamelib_entry = "game_tables";
    W->profile.gamelib_id = "abc123";
    tk_init();
    char why[256] = "";
    snprintf(dir, sizeof dir, "%s", th_tmpdir());
    CHECK(!nxrt_gamelib_present(dir));
    touch(in_dir("game_code.so"));
    FILE *f = fopen(in_dir("game_code.so.id"), "wb");
    fputs("zzz\n", f);
    fclose(f);
    CHECK(!nxrt_gamelib_present(dir));                                    // another build's id
    CHECK(!nxrt_gamelib_load(dir, why, sizeof why));
    CHECK(strstr(why, "built for another version") != NULL);
    CHECK(nxrt_gamelib_tables() == NULL);
    nxrt_shutdown();
    world(0);
    W->profile.gamelib_name = "game_code.so";
    W->profile.gamelib_entry = "game_tables";
    W->profile.gamelib_id = "abc123";
    tk_init();
    f = fopen(in_dir("game_code.so.id"), "wb");
    fputs("abc123\r\n", f);
    fclose(f);
    CHECK(nxrt_gamelib_present(dir));                                     // the id file matches (the file itself is not opened)
    CHECK(!nxrt_gamelib_load(dir, why, sizeof why));                      // ... but it is not a library
    CHECK(why[0] != 0);
    CHECK(!nxrt_gamelib_load(dir, why, sizeof why));                      // once: the first answer stays
}

static const th_case cases[] = {
    TH_CASE(t_load_and_bind, "CONTRACTS 4"),
    TH_CASE(t_dev_build_knob, "CONTRACTS 4 builds"),
    TH_CASE(t_interpose, "CONTRACTS 3 NXRT_F_RTLD_INTERPOSE"),
    TH_CASE(t_optional_modules, "CONTRACTS 4 module order"),
    TH_CASE(t_bad_files, "CONTRACTS 4 formats"),
    TH_CASE(t_boot, "CONTRACTS 8 boot"),
    TH_CASE(t_mods, "CONTRACTS 4 mods"),
    TH_CASE(t_gamelib_refusals, "CONTRACTS 4 game code"),
};
TH_MAIN(cases)
