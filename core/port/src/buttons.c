// core/port: button prompts follow the player's pad (burndown row 73 Stage B). The skeleton, where input-host's instance
// (defaults.c) and sys-host's instance (the hos bridge) both exist, calls binders/nxglue_buttons.h's nxglue_buttons_push
// once at the window step (before the game asks for fonts) and again after INPUTHOST_EV_FAMILY_CHANGED, _CAPTURE_DONE,
// _DEVICE_ADDED and _DEVICE_REMOVED, drained once per frame. Ports carry no glyph code. Split from defaults.c so it is
// tested without a window (tests/t_port_buttons.c). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "inputhost.h"
#include "switch_layout.h"   // inputhost_switch_layout: the layout every port gives inputhost_create
#include "syshost.h"
#include "nxglue_buttons.h"
#include "port_int.h"

void nxglue_port__buttons_push(struct SyshostInstance *hos, struct InputhostInstance *ih, const char *why) {
    if (!hos || !ih) return;
    SyshostButtonFacts f;
    int known = nxglue_buttons_facts(ih, &inputhost_switch_layout, &f);
    int r = nxglue_buttons_push(hos, ih, &inputhost_switch_layout);
    fprintf(stderr, "[buttons] prompts follow player 1 (%s): device=%u family=%u known=%d rc=%d\n", why ? why : "?",
            known ? (unsigned)f.device : 0u, known ? (unsigned)f.family : 0u, known, r);
}

int nxglue_port__buttons_pump(struct SyshostInstance *hos, struct InputhostInstance *ih) {
    if (!ih) return 0;
    uint32_t seen = 0;
    InputhostEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.size = sizeof ev;
    while (inputhost_event_next(ih, &ev)) {
        seen |= ev.type;
        memset(&ev, 0, sizeof ev);
        ev.size = sizeof ev;
    }
    const uint32_t want = INPUTHOST_EV_FAMILY_CHANGED | INPUTHOST_EV_CAPTURE_DONE | INPUTHOST_EV_DEVICE_ADDED |
                          INPUTHOST_EV_DEVICE_REMOVED;
    if (!(seen & want)) return 0;
    nxglue_port__buttons_push(hos, ih, (seen & INPUTHOST_EV_CAPTURE_DONE) ? "rebound" : (seen & INPUTHOST_EV_FAMILY_CHANGED) ? "pad family" : "device");
    return 1;
}
