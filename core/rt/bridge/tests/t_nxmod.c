// nxmod (bridge/nxmod.c, modding M2b): built-in and data mods against a synthetic main (tests/tools/nsogen.h) and a
// fake sys-host mod list: address expressions, guest memory read / write (permissions, code refused, never faults),
// polled watches (off by default, baseline, change, unwatch, limits), data [[watch]] toasts and [[hud]] lines.
// SPDX-License-Identifier: MIT
#include "tk.h"
#include <stdarg.h>
#include "tools/nsogen.h"
#include "nxmod.h"
#include "syshost_mods.h"

void nxrt_region_add(uint64_t addr, uint64_t size, uint32_t type, uint32_t perm);   // (kernel; boot.c does this)

// ---- a fake sys-host mod list: one data mod "watcher" with one [[watch]] and one [[hud]]
static uint32_t f_tier = SYSHOST_MODS_DATA, f_features, f_granted, f_on = 1;
static char f_at[64], f_hud[64];
uint32_t syshost_mods_count(const SyshostMods *m) { return m ? 1 : 0; }
uint32_t syshost_mods_tier(const SyshostMods *m) { (void)m; return f_tier; }
uint32_t syshost_mods_features(const SyshostMods *m) { (void)m; return f_features; }
int syshost_mods_get(const SyshostMods *m, uint32_t i, SyshostMod *out) {
    if (!m || i) return -1;
    memset(out, 0, sizeof *out);
    out->size = sizeof *out;
    out->status = SYSHOST_MOD_ST_OK;
    out->on = f_on;
    out->id = "watcher"; out->name = "Watcher"; out->version = "1"; out->authors = ""; out->description = ""; out->why = "";
    out->perms_wanted = SYSHOST_MOD_PERM_MEM_WRITE;
    out->perms_granted = f_granted;
    return 0;
}
int syshost_mods_option_get(const SyshostMods *m, uint32_t i, const char *key, char *buf, size_t n) {
    (void)m; (void)i;
    if (strcmp(key, "speed")) return -1;
    snprintf(buf, n, "fast");
    return 0;
}
int syshost_mods_option_set(SyshostMods *m, uint32_t i, const char *key, const char *value) { (void)m; (void)i; (void)value; return strcmp(key, "speed") ? -1 : 0; }
uint32_t syshost_mods_table_count(const SyshostMods *m, uint32_t i, const char *kind) { (void)m; (void)i; return !strcmp(kind, "watch") || !strcmp(kind, "hud") ? 1 : 0; }
const char *syshost_mods_table_value(const SyshostMods *m, uint32_t i, const char *kind, uint32_t j, const char *key) {
    (void)m; (void)i; (void)j;
    if (!strcmp(kind, "watch")) {
        if (!strcmp(key, "at")) return f_at;
        if (!strcmp(key, "size")) return "4";
        if (!strcmp(key, "on_change")) return "toast";
        if (!strcmp(key, "text")) return "value now {u32 main+0x3300}";
        return NULL;
    }
    if (!strcmp(kind, "hud") && !strcmp(key, "text")) return f_hud;
    return NULL;
}
static SyshostMods *FAKE = (SyshostMods *)(uintptr_t)0x1;   // only compared with NULL

// ---- the host table
static char toasts[8][96], logs[16][200], huds[NXMOD_HUD_LINES][96];
static int ntoast, nlog, nhud_calls;
static int h_toast(void *ctx, const char *key, const char *text, uint32_t ms) {
    (void)ctx; (void)ms;
    CHECK(!strncmp(key, "mod.", 4));
    if (ntoast < 8) snprintf(toasts[ntoast++], sizeof toasts[0], "%s", text);
    return 0;
}
static void h_log(void *ctx, const char *line) { (void)ctx; if (nlog < 16) snprintf(logs[nlog++], sizeof logs[0], "%s", line); }
static int h_hud(void *ctx, uint32_t line, const char *text, uint32_t anchor) {
    (void)ctx; (void)anchor;
    nhud_calls++;
    snprintf(huds[line], sizeof huds[0], "%s", text ? text : "");
    return 0;
}
static const NxmodHost HOST = {sizeof(NxmodHost), NXMOD_API, NULL, h_toast, h_hud, h_log, {0}};

// ---- the world: a synthetic main + sdk loaded, their regions placed as nxrt_boot places them
static char dir[800], pth[900];
static const NxrtModuleSpec specs[] = {{"main", 0, 0, 0}, {"sdk", 0, 0, 0}};
static NxrtModuleSpec specv[2];
static const NxrtBuildId builds[] = {{{1, 2, 3, 4, 5, 6, 7, 8}, "1.0.0", 0, 100}};
static const NxrtModule *MAIN;
static void world(void) {
    tk_world(0);
    snprintf(dir, sizeof dir, "%s", th_tmpdir());
    memcpy(specv, specs, sizeof specv);
    specv[0].base = G(0); specv[1].base = G(0x2000000);
    W->profile.modules = specv; W->profile.nmodules = 2;
    W->profile.builds = builds; W->profile.nbuilds = 1;
    tk_init();
    GMod m = {.nsym = 1, .id = {1, 2, 3, 4, 5, 6, 7, 8}}, s = {.nsym = 1, .gnu = true, .id = {9, 9, 9, 9, 9, 9, 9, 9}};
    m.sym[0] = (GSym){"data1", 0x3300, G_GLOBAL, 0, 1, 0};
    s.sym[0] = (GSym){"bar", 0x400, G_GLOBAL, 1, 1, 0};
    snprintf(pth, sizeof pth, "%s/main", dir); CHECK(gen_write(&m, pth));
    snprintf(pth, sizeof pth, "%s/sdk", dir); CHECK(gen_write(&s, pth));
    CHECK_EQ(nxrt_load(dir), NXRT_OK);
    uint32_t n;
    const NxrtModule *mods = nxrt_modules(&n);
    for (uint32_t i = 0; i < n; i++) {
        const NxrtModule *x = &mods[i];
        nxrt_region_add(x->base + x->text_off, x->ro_off - x->text_off, 3, 5);
        nxrt_region_add(x->base + x->ro_off, x->data_off - x->ro_off, 3, 1);
        nxrt_region_add(x->base + x->data_off, x->bytes - x->data_off, 4, 3);
    }
    MAIN = nxrt_module("main");
    CHECK(MAIN && MAIN->data_off <= 0x3300 && 0x3310 < MAIN->bytes);
}
static void init(SyshostMods *mods, uint32_t features) {
    ntoast = nlog = nhud_calls = 0;
    NxmodConfig c = {.size = sizeof c, .abi = NXMOD_API, .host = &HOST, .mods = mods, .features = features};
    CHECK_EQ(nxmod_init(&c), NXMOD_OK);
}
static const NxmodBuiltin BI = {sizeof(NxmodBuiltin), NXMOD_PERM_MEM_WRITE, "trainer", "Trainer", "1", "", "0102030405060708"};

static int fired;
static uint32_t last_old, last_now;
static void on_change(NxmodMod *m, uint64_t addr, const void *old, const void *now, uint32_t n, void *ctx) {
    (void)m; (void)addr; (void)ctx;
    CHECK_EQ(n, 4u);
    memcpy(&last_old, old, 4); memcpy(&last_now, now, 4);
    fired++;
}

static void t_off_by_default(void) {
    world();
    init(NULL, 0);
    NxmodMod *b = nxmod_register_builtin(&BI);
    CHECK(b != NULL);
    CHECK(nxmod_register_builtin(&BI) == NULL);                        // id taken
    uint64_t a;
    CHECK_EQ(nxmod_addr(b, "main+0x3300", &a), NXMOD_OK);
    uint32_t id;
    CHECK_EQ(nxmod_mem_watch(b, a, 4, on_change, NULL, &id), NXMOD_E_UNSUPPORTED);   // [hos] mod_mem_watch off
    nxmod_frame();                                                      // returns at once
    NxmodHookSpec hs = {sizeof hs, NXMOD_HOOK_BEFORE, "main+0x100", 0, 0, NULL, NULL};
    CHECK_EQ(nxmod_hook(b, &hs, &id), NXMOD_E_UNSUPPORTED);            // M4
    CHECK_EQ(nxmod_texture_reserved(b, NULL), NXMOD_E_UNSUPPORTED);
    nxmod_shutdown();
    CHECK_EQ(nxmod_mem_read(b, a, &id, 4), NXMOD_E_STATE);
}

static void t_memory(void) {
    world();
    init(NULL, 0);
    NxmodMod *b = nxmod_register_builtin(&BI);
    uint64_t a, p;
    CHECK_EQ(nxmod_addr(b, "main+0x3300", &a), NXMOD_OK);
    CHECK_EQ(a, MAIN->base + 0x3300);
    CHECK_EQ(nxmod_addr(b, "0x3300", &a), NXMOD_E_ARG);                // absolute: refused
    CHECK_EQ(nxmod_addr(b, "nope+0x10", &a), NXMOD_E_ARG);
    CHECK_EQ(nxmod_addr(b, "subsdk3+0x10", &a), NXMOD_E_RANGE);        // a valid name, not loaded
    CHECK_EQ(nxmod_addr(b, "main+0x3300->+0x8->+0x8->+0x8->+0x8->+0x8", &a), NXMOD_E_ARG);   // 5 steps
    uint32_t v = 0x11223344, r = 0;
    CHECK_EQ(nxmod_mem_write(b, MAIN->base + 0x3300, &v, 4), NXMOD_OK);
    CHECK_EQ(nxmod_mem_read(b, MAIN->base + 0x3300, &r, 4), NXMOD_OK);
    CHECK_EQ(r, v);
    CHECK_EQ(nxmod_mem_write(b, MAIN->base + MAIN->text_off, &v, 4), NXMOD_E_RANGE);   // code: never written
    CHECK_EQ(nxmod_mem_read(b, MAIN->base + MAIN->text_off, &r, 4), NXMOD_OK);          // but readable
    CHECK_EQ(nxmod_mem_read(b, MAIN->base + MAIN->bytes - 2, &r, 4), NXMOD_E_RANGE);    // runs past the region
    CHECK_EQ(nxmod_mem_read(b, G(0x6000000), &r, 4), NXMOD_E_RANGE);                    // unmapped: no fault
    // a pointer step: data1 + 8 holds a pointer to data1 + 0x10
    p = MAIN->base + 0x3310;
    CHECK_EQ(nxmod_mem_write(b, MAIN->base + 0x3308, &p, 8), NXMOD_OK);
    CHECK_EQ(nxmod_addr(b, "main+0x3308->+0x4", &a), NXMOD_OK);
    CHECK_EQ(a, MAIN->base + 0x3314);
    p = 0;
    CHECK_EQ(nxmod_mem_write(b, MAIN->base + 0x3308, &p, 8), NXMOD_OK);
    CHECK_EQ(nxmod_addr(b, "main+0x3308->+0x4", &a), NXMOD_E_RANGE);   // NULL pointer: not set up
    // the wrong build: addresses refused
    NxmodBuiltin other = BI; other.id = "other"; other.build = "deadbeef";
    NxmodMod *o = nxmod_register_builtin(&other);
    CHECK_EQ(nxmod_addr(o, "main+0x3300", &a), NXMOD_E_BUILD);
    // no write permission declared
    NxmodBuiltin ro = BI; ro.id = "reader"; ro.perms = 0;
    NxmodMod *q = nxmod_register_builtin(&ro);
    CHECK_EQ(nxmod_mem_write(q, MAIN->base + 0x3300, &v, 4), NXMOD_E_PERM);
    nxmod_shutdown();
}

static void t_watch(void) {
    world();
    init(NULL, NXMOD_F_MEM_WATCH);
    NxmodMod *b = nxmod_register_builtin(&BI);
    uint32_t id, v = 1, id2;
    uint64_t a = MAIN->base + 0x3300;
    CHECK_EQ(nxmod_mem_write(b, a, &v, 4), NXMOD_OK);
    CHECK_EQ(nxmod_mem_watch(b, a, 4, on_change, NULL, &id), NXMOD_OK);
    CHECK_EQ(nxmod_mem_watch(b, G(0x6000000), 4, on_change, NULL, &id2), NXMOD_E_RANGE);
    fired = 0;
    nxmod_frame();                                                      // baseline
    nxmod_frame();
    CHECK_EQ(fired, 0);
    v = 2;
    CHECK_EQ(nxmod_mem_write(b, a, &v, 4), NXMOD_OK);
    nxmod_frame();
    CHECK_EQ(fired, 1);
    CHECK_EQ(last_old, 1u); CHECK_EQ(last_now, 2u);
    nxmod_frame();
    CHECK_EQ(fired, 1);                                                 // no change, no call
    NxmodInfo info = {.size = sizeof info};
    CHECK_EQ(nxmod_info(b, &info), NXMOD_OK);
    CHECK_EQ(info.watches, 1u); CHECK(info.builtin);
    CHECK_EQ(nxmod_mem_unwatch(b, id), NXMOD_OK);
    CHECK_EQ(nxmod_mem_unwatch(b, id), NXMOD_E_ARG);
    v = 3; nxmod_mem_write(b, a, &v, 4); nxmod_frame();
    CHECK_EQ(fired, 1);
    // limits: 64 watches, 64 KiB in all
    for (uint32_t i = 0; i < NXMOD_WATCHES; i++) CHECK_EQ(nxmod_mem_watch(b, a, 4, on_change, NULL, &id), NXMOD_OK);
    CHECK_EQ(nxmod_mem_watch(b, a, 4, on_change, NULL, &id), NXMOD_E_FULL);
    CHECK_EQ(nxmod_mem_unwatch(b, id), NXMOD_OK);                       // the last id still names its watch
    CHECK_EQ(nxmod_mem_watch(b, a, 4, on_change, NULL, &id), NXMOD_OK); // its place is free again
    nxmod_shutdown();
}

static void t_data_mod(void) {
    world();
    // mod_mem_watch off (the default): the mod loads, its watch and HUD line are skipped with one log line
    snprintf(f_at, sizeof f_at, "main+0x3300");
    snprintf(f_hud, sizeof f_hud, "v={u32 main+0x3300}");
    f_features = 0; f_granted = 0; f_tier = SYSHOST_MODS_DATA;
    init(FAKE, 0);
    NxmodMod *m = nxmod_find("watcher");
    CHECK(m && nxmod_enabled(m));
    CHECK_EQ(nlog, 1);
    CHECK(strstr(logs[0], "mod_mem_watch is off") != NULL);
    char buf[16];
    CHECK_EQ(nxmod_option_get(m, "speed", buf, sizeof buf), NXMOD_OK);
    CHECK(!strcmp(buf, "fast"));
    uint32_t v = 7;
    CHECK_EQ(nxmod_mem_write(m, MAIN->base + 0x3300, &v, 4), NXMOD_E_PERM);   // tier data: no writes
    nxmod_shutdown();
    // granted but tier data: still no writes; tier full + grant: writes
    f_granted = SYSHOST_MOD_PERM_MEM_WRITE;
    init(FAKE, 0);
    CHECK_EQ(nxmod_mem_write(nxmod_find("watcher"), MAIN->base + 0x3300, &v, 4), NXMOD_E_PERM);
    nxmod_shutdown();
    f_tier = SYSHOST_MODS_FULL;
    init(FAKE, 0);
    CHECK_EQ(nxmod_mem_write(nxmod_find("watcher"), MAIN->base + 0x3300, &v, 4), NXMOD_OK);
    nxmod_shutdown();
    // the profile value on (sys-host's reading): the [[watch]] toasts on a change, the HUD line follows the value
    f_features = SYSHOST_MODS_F_MEM_WATCH; f_tier = SYSHOST_MODS_DATA; f_granted = 0;
    init(FAKE, 0);
    m = nxmod_find("watcher");
    NxmodMod *b = nxmod_register_builtin(&BI);
    nxmod_frame();
    CHECK_EQ(ntoast, 0);
    CHECK(!strcmp(huds[0], "v=7"));
    v = 9;
    CHECK_EQ(nxmod_mem_write(b, MAIN->base + 0x3300, &v, 4), NXMOD_OK);
    nxmod_frame();
    CHECK_EQ(ntoast, 1);
    CHECK(!strcmp(toasts[0], "value now 9"));
    CHECK(!strcmp(huds[0], "v=9"));
    int calls = nhud_calls;
    nxmod_frame();
    CHECK_EQ(nhud_calls, calls);                                        // unchanged text: not sent again
    nxmod_shutdown();
    // a bad address in a data watch: refused at bind (logged), the mod still runs
    snprintf(f_at, sizeof f_at, "0x1234");
    init(FAKE, 0);
    CHECK(nxmod_enabled(nxmod_find("watcher")));
    CHECK(nlog >= 1 && strstr(logs[0], "refused") != NULL);
    nxmod_shutdown();
    f_features = 0;
}

static const th_case cases[] = {
    TH_CASE(t_off_by_default, "CONTRACTS 12 profile mod_mem_watch off, hooks M4"),
    TH_CASE(t_memory, "CONTRACTS 12 guest memory, address expressions"),
    TH_CASE(t_watch, "CONTRACTS 12 watches"),
    TH_CASE(t_data_mod, "CONTRACTS 12 data mods, tiers, grants"),
};
TH_MAIN(cases)
