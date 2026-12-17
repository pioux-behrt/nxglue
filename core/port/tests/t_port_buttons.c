// G0: the skeleton's button-prompt feed (src/buttons.c) over fakes of input-host and sys-host: one push at start, one
// after each of the four events (drained together: one push), none for other events, nothing without an instance.
// SPDX-License-Identifier: MIT
#include "th.h"
#include <string.h>
#include "port_int.h"
#include "inputhost.h"
#include "syshost.h"

static int f_ih_obj, f_hos_obj, f_pushes;
static SyshostButtonFacts f_last;
static uint32_t f_queue[8];
static int f_qn, f_qi;
static InputhostPlayerInfo f_pi;
InputhostErr inputhost_player_info(InputhostInstance *ih, int player, InputhostPlayerInfo *out) {
    CHECK(ih == (InputhostInstance *)&f_ih_obj && player == 0);
    *out = f_pi;
    out->size = sizeof *out;
    return INPUTHOST_OK;
}
InputhostErr inputhost_bind_get(InputhostInstance *ih, int player, int dev, int control, int *host_code) {
    (void)ih, (void)player, (void)dev, (void)control;
    *host_code = 0;
    return INPUTHOST_E_INVALID;
}
int inputhost_event_next(InputhostInstance *ih, InputhostEvent *out) {
    (void)ih;
    if (f_qi >= f_qn) return 0;
    out->type = f_queue[f_qi++];
    return 1;
}
int syshost_pl_buttons(SyshostInstance *inst, const SyshostButtonFacts *facts) {
    CHECK(inst == (SyshostInstance *)&f_hos_obj);
    f_pushes++;
    f_last = *facts;
    return SYSHOST_OK;
}
static void queue(int n) { f_qn = n, f_qi = 0; memset(f_queue, 0, sizeof f_queue); }
static InputhostInstance *ih(void) { return (InputhostInstance *)&f_ih_obj; }
static SyshostInstance *hos(void) { return (SyshostInstance *)&f_hos_obj; }

static void t_start_push(void) {
    f_pi.connected = 1, f_pi.device_id = 3, f_pi.family = INPUTHOST_FAMILY_PLAYSTATION;
    nxglue_port__buttons_push(hos(), ih(), "start");
    CHECK(f_pushes == 1);
    CHECK(f_last.device == SYSHOST_BTN_DEV_PAD);
    CHECK(f_last.family == SYSHOST_BTN_FAM_PLAYSTATION);
}
static void t_events(void) {
    static const uint32_t push[] = {INPUTHOST_EV_FAMILY_CHANGED, INPUTHOST_EV_CAPTURE_DONE, INPUTHOST_EV_DEVICE_ADDED,
                                    INPUTHOST_EV_DEVICE_REMOVED};
    for (unsigned i = 0; i < 4; i++) {
        int before = f_pushes;
        queue(0);
        f_queue[0] = push[i], f_qn = 1;
        CHECK(nxglue_port__buttons_pump(hos(), ih()) == 1);
        CHECK(f_pushes == before + 1);
    }
    int before = f_pushes;   // (two events in one frame: one push)
    f_queue[0] = INPUTHOST_EV_DEVICE_ADDED, f_queue[1] = INPUTHOST_EV_FAMILY_CHANGED, f_qn = 2, f_qi = 0;
    CHECK(nxglue_port__buttons_pump(hos(), ih()) == 1);
    CHECK(f_pushes == before + 1);
    CHECK(f_qi == 2);
}
static void t_other_events(void) {
    f_queue[0] = INPUTHOST_EV_PLAYER_CHANGED, f_queue[1] = INPUTHOST_EV_CHORD, f_qn = 2, f_qi = 0;
    CHECK(nxglue_port__buttons_pump(hos(), ih()) == 0);
    CHECK(f_pushes == 0);
    f_qn = 0, f_qi = 0;
    CHECK(nxglue_port__buttons_pump(hos(), ih()) == 0);
    CHECK(f_pushes == 0);
}
static void t_no_instance(void) {
    nxglue_port__buttons_push(NULL, ih(), "start");
    nxglue_port__buttons_push(hos(), NULL, "start");
    CHECK(nxglue_port__buttons_pump(hos(), NULL) == 0);
    CHECK(f_pushes == 0);
}
static const th_case cases[] = {
    TH_CASE(t_start_push, "row 73 buttons-push"),
    TH_CASE(t_events, "row 73 buttons-push"),
    TH_CASE(t_other_events, "row 73 buttons-push"),
    TH_CASE(t_no_instance, "row 73 buttons-push"),
};
TH_MAIN(cases)
