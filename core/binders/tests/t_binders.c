// G0: the binders (nxglue_gfxhost.h, nxglue_inputhost.h, nxglue_menu.h, nxglue_buttons.h) compiled against the modules' real headers,
// with the module calls they make stubbed here (no module is linked: CONTRACTS 1). Each test runs in its own child,
// so the binders' file-static state is fresh. SPDX-License-Identifier: MIT
#include "tu.h"
#include "nxglue_gfxhost.h"
#define NXGLUE_MENU_TEXT_DEFINE 1   // (the SDK rows' entry point: nxglue_text_entry_plain)
#include "nxglue_menu.h"
#include "nxglue_buttons.h"
#include "nxglue_syshost.h"
#ifdef GFXHOST_ALLOW_STAGE_A
#error "the gfx-host binder must not need the stage-A header (CONTRACTS r60)"
#endif

// ---- stubs of the module calls the binders make
static int n_quit, n_attach, n_event, n_frame, n_stop, n_ui_state, n_ui_result, n_menu_pad;
static int consume_every;           // inputhost_sdl_event consumes every Nth event (0: none)
static uint32_t focus_last = 99, ui_flags_last, ui_buttons, frame_ret;
static int menu_quit_at;            // gfxhost_menu_pad reports EV_QUIT on this call (0: never)
static uint32_t menu_open, menu_events;
static InputhostSdl *const fake_sdl = (InputhostSdl *)(uintptr_t)0x5d1;
static InputhostInstance *const fake_ih = (InputhostInstance *)(uintptr_t)0x160;
void gfxhost_quit(struct GfxhostInstance *inst) { (void)inst; n_quit++; tu_rec('Q'); }
InputhostErr inputhost_sdl_attach(InputhostInstance *ih, InputhostSdl **out) { CHECK(ih == fake_ih); n_attach++; *out = fake_sdl; return INPUTHOST_OK; }
int inputhost_sdl_event(InputhostSdl *s, const SDL_Event *e) { (void)e; CHECK(s == fake_sdl); n_event++; return consume_every && n_event % consume_every == 0; }
InputhostErr inputhost_focus_set(InputhostInstance *ih, uint32_t focus) { (void)ih; focus_last = focus; return INPUTHOST_OK; }
uint32_t inputhost_frame(InputhostInstance *ih, uint64_t frame_no) { (void)ih, (void)frame_no; n_frame++; tu_rec('F'); return frame_ret; }
void inputhost_rumble_stop_all(InputhostInstance *ih) { (void)ih; n_stop++; tu_rec('R'); }
InputhostErr inputhost_ui_state(InputhostInstance *ih, InputhostPadState *out) { (void)ih; n_ui_state++; out->buttons = ui_buttons; return INPUTHOST_OK; }
InputhostErr inputhost_ui_result(InputhostInstance *ih, const InputhostPadState *game, uint32_t flags) { (void)ih, (void)game; n_ui_result++; ui_flags_last = flags; return INPUTHOST_OK; }
uint32_t gfxhost_menu_pad(struct GfxhostInstance *inst, const GfxhostPadState *in, GfxhostMenuOut *out) {
    (void)inst;
    n_menu_pad++;
    tu_rec('M');
    out->open = menu_open, out->mask_game = menu_open, out->game = *in;
    out->events = menu_events | (menu_quit_at && n_menu_pad == menu_quit_at ? GFXHOST_MENU_EV_QUIT : 0);
    return 0;
}
static struct GfxhostInstance *const fake_inst = (struct GfxhostInstance *)(uintptr_t)0x2b0;
// text entry: gfx-host's keyboard state and input-host's text queue
static uint32_t text_state = 0x108u;   // (gfxhost_text_poll's answer: GFXHOST_E_NOT_FOUND, none opened yet)
static char text_fed[64], text_q[4][16];
static int text_qn, n_run;
uint32_t gfxhost_text_poll(struct GfxhostInstance *inst, GfxhostTextResult *out) { CHECK(inst == fake_inst); (void)out; return text_state; }
uint32_t gfxhost_text_feed(struct GfxhostInstance *inst, const char *utf8) {
    CHECK(inst == fake_inst);
    size_t n = strlen(text_fed);
    snprintf(text_fed + n, sizeof text_fed - n, "%s", utf8);
    return 0;
}
InputhostErr inputhost_text_next(InputhostInstance *ih, char *utf8, int cap) {
    CHECK(ih == fake_ih);
    if (!text_qn) return INPUTHOST_E_NO_DEVICE;
    snprintf(utf8, (size_t)cap, "%s", text_q[0]);
    memmove(text_q[0], text_q[1], sizeof text_q[0] * (size_t)--text_qn);
    return INPUTHOST_OK;
}
static void text_push(const char *t) { snprintf(text_q[text_qn++], sizeof text_q[0], "%s", t); }
uint32_t gfxhost_text_run(struct GfxhostInstance *inst, const GfxhostTextEntry *e, GfxhostTextResult *out) {
    CHECK(inst == fake_inst && e->size == sizeof *e && e->max_chars == 10 && !strcmp(e->initial, "Link") && e->pump);
    n_run++;
    e->pump(e->pump_ctx), e->pump(e->pump_ctx);   // (two turns of the wait)
    snprintf(out->text, sizeof out->text, "Yuna");
    return out->state = GFXHOST_TEXT_OK;
}

// button prompts: input-host's facts (player info, bindings) and sys-host's setter
static InputhostPlayerInfo pi_now;
static int bind_pad[8], bind_key[8], n_buttons;
static SyshostButtonFacts buttons_last;
static SyshostInstance *const fake_hos = (SyshostInstance *)(uintptr_t)0x405;
InputhostErr inputhost_player_info(InputhostInstance *ih, int player, InputhostPlayerInfo *out) {
    CHECK(ih == fake_ih && player == 0 && out->size >= sizeof *out);
    uint32_t s = out->size;
    *out = pi_now, out->size = s;
    return INPUTHOST_OK;
}
InputhostErr inputhost_bind_get(InputhostInstance *ih, int player, int dev_class, int control, int *host_code) {
    CHECK(ih == fake_ih && player == 0 && control >= 0 && control < 8);
    *host_code = dev_class == INPUTHOST_DEV_PAD ? bind_pad[control] : bind_key[control];
    return INPUTHOST_OK;
}
int syshost_pl_buttons(SyshostInstance *inst, const SyshostButtonFacts *f) { CHECK(inst == fake_hos); n_buttons++; buttons_last = *f; return SYSHOST_OK; }

// ---- the port's own hooks (chained after the binders' parts)
static int port_input, port_tick, port_frame;
static void p_input(void *c, const SDL_Event *e) { (void)c, (void)e; port_input++; }
static void p_tick(void *c, bool f) { (void)c, (void)f; port_tick++; }
static void p_frame(void *c, uint64_t n) { (void)c, (void)n; port_frame++; tu_rec('f'); }
static void p_save(void *c) { (void)c; tu_rec('S'); }
static void p_outputs(void *c) { (void)c; tu_rec('O'); }
static void p_backend(void *c) { (void)c; tu_rec('P'); }
static NxglueConfig port_config(void) {
    NxglueConfig c = tu_config();
    c.hooks.input_event = p_input, c.hooks.tick = p_tick, c.hooks.frame = p_frame;
    c.hooks.quit_save = p_save, c.hooks.quit_stop_outputs = p_outputs, c.hooks.quit_backend = p_backend;
    return c;
}

// CONTRACTS 5 + 8.1-8.2: the quit sequence with both binders: the rumble stop, then the port's outputs; gfxhost_quit,
// then the port's backend.
static void t_quit_chain(void) {
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    nxglue_gfxhost_bind(&c.hooks);
    nxglue_gfxhost_bind(&c.hooks);      // (a second call changes nothing: gfxhost_quit runs once)
    nxglue_inputhost_set(fake_ih);
    tu_start(&c);
    if (!setjmp(tu_jmp)) { nxglue_quit("test"); CHECK(!"nxglue_quit returned"); }
    CHECK_EQ(tu_terminated, 1);
    CHECK_STR(tu_log, "SROQP");
}

// CONTRACTS 8.1: the window table is nxglue's, the overlay the port's.
static void ov(void *cmd, uint32_t w, uint32_t h, int64_t f) { (void)cmd, (void)w, (void)h, (void)f; }
static void t_window_table(void) {
    GfxhostWindow w = nxglue_gfxhost_window(ov);
    CHECK_EQ(w.size, sizeof(GfxhostWindow));
    CHECK(w.instance_extensions == nxglue_vk_instance_extensions && w.create_surface == nxglue_vk_create_surface);
    CHECK(w.refresh_hz == nxglue_refresh_hz && w.presented == nxglue_presented && w.save_png == nxglue_save_png);
    CHECK(w.overlay == ov && w.pixel_size != NULL);
}

// CONTRACTS 8.2: every event goes to the back end (attached once, at the first tick or event); a consumed one stops there.
static void t_input_consumed(void) {
    static const uint32_t types[] = {SDL_EVENT_GAMEPAD_BUTTON_DOWN, SDL_EVENT_KEY_DOWN, SDL_EVENT_GAMEPAD_AXIS_MOTION,
                                     SDL_EVENT_KEY_UP, SDL_EVENT_GAMEPAD_BUTTON_UP, SDL_EVENT_WINDOW_SHOWN};
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 6, .types = types, .ntypes = 6};
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    nxglue_inputhost_set(fake_ih);
    consume_every = 2;
    tu_stop_after = 3;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    CHECK_EQ(n_attach, 1);
    CHECK_EQ(n_event, 6);
    CHECK_EQ(port_input, 3);           // (events 2, 4, 6 were consumed)
    CHECK(port_tick > 0);
}

// CONTRACTS 8.2: no event at all after the instance is set (the setup screens took SDL's start-up GAMEPAD_ADDED, a
// pad nobody opened sends nothing): the first tick attaches the back end, so the connected pads are added (12-10).
static void t_attach_without_events(void) {
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 0};
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    nxglue_inputhost_set(fake_ih);
    tu_stop_after = 2;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    CHECK_EQ(n_attach, 1);
    CHECK_EQ(n_event, 0);
    CHECK(port_tick > 0);
}

// CONTRACTS 8.2: before nxglue_inputhost_set the binder only passes events on.
static void t_input_no_instance(void) {
    tu_src = (TuSrc){.ev_ns = 1000, .queued = 4, .type = SDL_EVENT_GAMEPAD_BUTTON_DOWN};
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    tu_stop_after = 2;
    tu_start(&c);
    CHECK_EQ(nxglue_run(), 7);
    CHECK_EQ(n_attach, 0);
    CHECK_EQ(n_event, 0);
    CHECK_EQ(port_input, 4);
    CHECK_EQ(focus_last, 99u);
}

// CONTRACTS 8.2: focus GAME until the window had the focus once; NONE when it loses it; GAME again when it is back.
static void t_focus_rule(void) {
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    nxglue_inputhost_set(fake_ih);
    c.hooks.tick(NULL, false);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_GAME);
    c.hooks.tick(NULL, true);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_GAME);
    c.hooks.tick(NULL, false);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_NONE);
    c.hooks.tick(NULL, true);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_GAME);
    CHECK_EQ(port_tick, 4);
}

// CONTRACTS 8.3: a frame feeds the menu, then inputhost_frame; a host script's UI change feeds it again; the port's
// frame hook last.
static void t_frame_feeds(void) {
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    CHECK(nxglue_menu_bind(&c.hooks, NULL));
    nxglue_inputhost_set(fake_ih);
    nxglue_menu_set(fake_inst);
    c.hooks.frame(NULL, 1);
    CHECK_STR(tu_log, "MFf");
    frame_ret = INPUTHOST_FRAME_UI_CHANGED;
    c.hooks.frame(NULL, 2);
    CHECK_STR(tu_log, "MFfMFMf");
    CHECK_EQ(port_frame, 2);
}

// CONTRACTS 8.3: the menu's Quit ends the loop through nxglue's quit sequence ("menu").
static void t_menu_quit(void) {
    tu_src = (TuSrc){.ev_ns = 1000000, .queued = -1, .type = SDL_EVENT_GAMEPAD_BUTTON_DOWN};   // (1 ms each: ~16 per drain)
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    CHECK(nxglue_menu_bind(&c.hooks, NULL));
    nxglue_inputhost_set(fake_ih);
    nxglue_menu_set(fake_inst);
    menu_quit_at = 3;                  // (1: the attach's feed, 2 and 3: the first two pad events)
    tu_start(&c);
    if (!setjmp(tu_jmp)) { nxglue_run(); CHECK(!"nxglue_run returned"); }
    CHECK_EQ(tu_terminated, 1);
    CHECK(strstr(tu_text, "quit (menu)"));
    CHECK(strstr(tu_log, "SROP"));   // (no gfx-host binder here: the port's backend only)
}

// CONTRACTS 8.3: an open menu masks the game; the port's captured hook masks it too; a key event feeds only when it
// changed the menu's buttons.
static bool cap_on;
static uint32_t ev_seen;
static bool m_captured(void *c) { (void)c; return cap_on; }
static void m_events(void *c, uint32_t ev) { (void)c; ev_seen |= ev; }
static void t_menu_mask(void) {
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    NxglueMenuHooks mh = {.size = sizeof mh, .events = m_events, .captured = m_captured};
    CHECK(nxglue_menu_bind(&c.hooks, &mh));
    nxglue_inputhost_set(fake_ih);
    nxglue_menu_set(fake_inst);
    SDL_Event k;
    memset(&k, 0, sizeof k);
    k.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    c.hooks.input_event(NULL, &k);     // (attach feed + the pad event's feed)
    CHECK_EQ(n_menu_pad, 2);
    CHECK_EQ(ui_flags_last, 0u);
    CHECK(!nxglue_menu_masked());
    menu_open = 1, menu_events = GFXHOST_MENU_EV_OPENED;
    c.hooks.input_event(NULL, &k);
    CHECK_EQ(ui_flags_last, (uint32_t)(INPUTHOST_UI_MASK_GAME | INPUTHOST_UI_OPEN));
    CHECK(nxglue_menu_open() && nxglue_menu_masked());
    CHECK_EQ(ev_seen, (uint32_t)GFXHOST_MENU_EV_OPENED);
    menu_open = 0, menu_events = 0, cap_on = true;
    k.type = SDL_EVENT_KEY_DOWN;
    c.hooks.input_event(NULL, &k);     // (the menu's buttons did not change: no feed)
    CHECK_EQ(n_menu_pad, 3);
    ui_buttons = GFXHOST_PAD_EAST;
    c.hooks.input_event(NULL, &k);
    CHECK_EQ(n_menu_pad, 4);
    CHECK_EQ(ui_flags_last, (uint32_t)INPUTHOST_UI_MASK_GAME);
    CHECK(!nxglue_menu_open() && nxglue_menu_masked());
    CHECK_EQ(port_input, 4);
}

// CONTRACTS 8.6: text entry. The tick sets focus TEXT while a keyboard is up (NONE still wins when the window lost the
// focus); every feed, a key or text event's included, first hands the typed text to the open keyboard (and leaves the
// queue alone when none is up); nxglue_text_entry_plain is the blocking run with the feed as its pump.
static void t_text_route(void) {
    NxglueConfig c = port_config();
    nxglue_inputhost_bind(&c.hooks);
    CHECK(nxglue_menu_bind(&c.hooks, NULL));
    nxglue_inputhost_set(fake_ih);
    nxglue_menu_set(fake_inst);
    c.hooks.tick(NULL, true);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_GAME);
    text_state = GFXHOST_TEXT_OPEN;
    c.hooks.tick(NULL, true);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_TEXT);
    c.hooks.tick(NULL, false);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_NONE);
    c.hooks.tick(NULL, true);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_TEXT);
    SDL_Event k;
    memset(&k, 0, sizeof k);
    k.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    c.hooks.input_event(NULL, &k);   // (the attach feed and the event's)
    int pads = n_menu_pad;
    text_push("Ak"), text_push("\r");
    k.type = SDL_EVENT_TEXT_INPUT;
    c.hooks.input_event(NULL, &k);   // (no button changed: no menu feed, but the text goes in)
    CHECK_STR(text_fed, "Ak\r");
    CHECK_EQ(n_menu_pad, pads);
    text_state = GFXHOST_TEXT_OK, text_push("x");
    k.type = SDL_EVENT_KEY_DOWN;
    c.hooks.input_event(NULL, &k);
    CHECK_STR(text_fed, "Ak\r");
    CHECK_EQ(text_qn, 1);   // (closed: the queue is not drained)
    c.hooks.tick(NULL, true);
    CHECK_EQ(focus_last, (uint32_t)INPUTHOST_FOCUS_GAME);
    char out[16];
    CHECK_EQ(nxglue_text_entry_plain("Name", "Link", 0, 10, 0, out, sizeof out), (uint32_t)GFXHOST_TEXT_OK);
    CHECK_STR(out, "Yuna");
    CHECK_EQ(n_run, 1);
    CHECK_EQ(n_menu_pad, pads + 2);   // (the pump: one menu feed per turn)
}

// CONTRACTS 8.4: the facts sys-host gets: the device class, the family, each console control's bound position / key
static void t_buttons_facts(void) {
    static const InputhostControl ctl[4] = {
        {INPUTHOST_CTL_BUTTON, INPUTHOST_BTN_EAST, "A", "a", "A", INPUTHOST_PADH_EAST, 14},
        {INPUTHOST_CTL_BUTTON, INPUTHOST_BTN_SOUTH, "B", "b", "B", INPUTHOST_PADH_SOUTH, 13},
        {INPUTHOST_CTL_BUTTON, INPUTHOST_BTN_LTRIGGER, "ZL", "zl", "ZL", INPUTHOST_PADH_LTRIGGER, 30},
        {INPUTHOST_CTL_STICK_DIR, INPUTHOST_DIR_LS_UP, "Left stick Up", "ls_up", NULL, -1, 26}};
    static const InputhostLayout lay = {sizeof(InputhostLayout), "t", 4, ctl};
    // a PlayStation pad, console A rebound to south, B unbound
    memset(&pi_now, 0, sizeof pi_now);
    pi_now.connected = 1, pi_now.device_id = 3, pi_now.family = INPUTHOST_FAMILY_PLAYSTATION;
    bind_pad[0] = INPUTHOST_PADH_SOUTH, bind_pad[1] = -1, bind_pad[2] = INPUTHOST_PADH_LTRIGGER;
    bind_key[0] = 14, bind_key[1] = 13, bind_key[2] = 0;
    CHECK_EQ(nxglue_buttons_push(fake_hos, fake_ih, &lay), SYSHOST_OK);
    CHECK_EQ(n_buttons, 1);
    const SyshostButtonFacts *f = &buttons_last;
    CHECK_EQ(f->size, (uint32_t)sizeof *f);
    CHECK_EQ(f->device, (uint32_t)SYSHOST_BTN_DEV_PAD); CHECK_EQ(f->family, (uint32_t)SYSHOST_BTN_FAM_PLAYSTATION);
    CHECK_EQ(f->pad[SYSHOST_BTN_A], SYSHOST_BTN_POS_SOUTH); CHECK_EQ((int)f->pad[SYSHOST_BTN_B], -1);
    CHECK_EQ(f->pad[SYSHOST_BTN_ZL], SYSHOST_BTN_POS_L2);
    CHECK_EQ(f->pad[SYSHOST_BTN_HOME], SYSHOST_BTN_POS_GUIDE);      // (not in the layout: the console's own position)
    CHECK_EQ(f->key[SYSHOST_BTN_A], 14); CHECK_EQ(f->key[SYSHOST_BTN_B], 13); CHECK_EQ(f->key[SYSHOST_BTN_ZL], 0);
    // no pad: the keyboard; a built-in pad: family BUILTIN, no letters
    pi_now.device_id = 0, pi_now.family = INPUTHOST_FAMILY_GENERIC;
    nxglue_buttons_push(fake_hos, fake_ih, &lay);
    CHECK_EQ(buttons_last.device, (uint32_t)SYSHOST_BTN_DEV_KEYBOARD);
    pi_now.device_id = 5, pi_now.builtin = 1;
    nxglue_buttons_push(fake_hos, fake_ih, &lay);
    CHECK_EQ(buttons_last.device, (uint32_t)SYSHOST_BTN_DEV_PAD); CHECK_EQ(buttons_last.family, (uint32_t)SYSHOST_BTN_FAM_BUILTIN);
    CHECK_EQ(buttons_last.letters, (uint32_t)SYSHOST_BTN_FAM_GENERIC);
    // no input instance or layout: sys-host is not called (it keeps its default picture)
    CHECK_EQ(nxglue_buttons_push(fake_hos, NULL, &lay), SYSHOST_OK);
    CHECK_EQ(nxglue_buttons_push(fake_hos, fake_ih, NULL), SYSHOST_OK);
    CHECK_EQ(n_buttons, 3);
    CHECK_EQ(nxglue_buttons_push(NULL, fake_ih, &lay), SYSHOST_E_INVALID);
}

// review F26 (11-21), CONTRACTS 8: the sys-host binder keeps the port's earlier quit_requested (either one true is a
// quit); a second bind changes nothing.
static int hh_quit_sig, hh_terminated;
int syshost_plat_quit_requested(void) { return hh_quit_sig; }
void syshost_plat_terminate(void) { hh_terminated++; }
static int port_quit_flag, port_quit_asked;
static bool port_quit(void *ctx) { (void)ctx; port_quit_asked++; return port_quit_flag != 0; }
static void t_syshost_quit_chain(void) {
    NxglueHooks h;
    memset(&h, 0, sizeof h);
    h.quit_requested = port_quit;
    nxglue_syshost_bind(&h);
    nxglue_syshost_bind(&h);
    CHECK(h.terminate == syshost_plat_terminate);
    CHECK(!h.quit_requested(NULL));
    CHECK_EQ(port_quit_asked, 1);
    port_quit_flag = 1;
    CHECK(h.quit_requested(NULL));
    port_quit_flag = 0;
    hh_quit_sig = 15;
    CHECK(h.quit_requested(NULL));
    NxglueHooks bare;
    memset(&bare, 0, sizeof bare);
    nxglue_syshost__s()->prev_quit = NULL;
    nxglue_syshost_bind(&bare);   // (no earlier hook: sys-host's flag alone)
    hh_quit_sig = 0;
    CHECK(!bare.quit_requested(NULL));
}

static const th_case cases[] = {
    TH_CASE(t_syshost_quit_chain, "CONTRACTS 8; review F26"),
    TH_CASE(t_quit_chain, "CONTRACTS 5, 8.1, 8.2"),
    TH_CASE(t_window_table, "CONTRACTS 8.1"),
    TH_CASE(t_input_consumed, "CONTRACTS 8.2"),
    TH_CASE(t_input_no_instance, "CONTRACTS 8.2"),
    TH_CASE(t_attach_without_events, "CONTRACTS 8.2: attach at the first tick (pad dead after the setup screens, 12-10)"),
    TH_CASE(t_focus_rule, "CONTRACTS 8.2"),
    TH_CASE(t_frame_feeds, "CONTRACTS 8.3"),
    TH_CASE(t_menu_quit, "CONTRACTS 8.3"),
    TH_CASE(t_menu_mask, "CONTRACTS 8.3"),
    TH_CASE(t_text_route, "CONTRACTS 8.6"),
    TH_CASE(t_buttons_facts, "CONTRACTS 8.4"),
};
TH_MAIN(cases)
