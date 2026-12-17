// Compile-only check of nxglue_rt_hid.h (make binders-check): the hid binder against the compat headers, input-host's
// guest SDK header and the bridge, with the port hook and the watch knob named as a port does. The prototypes come
// first (as through a port header), then the body; a third include adds nothing.
// SPDX-License-Identifier: MIT
#include "hle.h"
#include "kernel.h"
#define NXRT_HID_PROTOTYPES_ONLY
#include "nxglue_rt_hid.h"
#undef NXRT_HID_PROTOTYPES_ONLY
static int tst_polls;
static void tst_poll(Cpu *c, uint32_t npad_id, uint64_t id_addr) { (void)c, (void)npad_id, (void)id_addr; tst_polls++; }
#define NXRT_HID_WATCH_ENV "TST_WATCH_PAD"
#define NXRT_HID_ON_STATE(c, npad_id, id_addr) tst_poll(c, npad_id, id_addr)
static struct InputhostInstance *tst_ih(void) { return NULL; }
#define NXRT_HID_INSTANCE() tst_ih()
#include "nxglue_rt_hid.h"
#include "nxglue_rt_hid.h"
#ifndef NXRT_HID_BODY_
#error "the body was not compiled"
#endif
void tst_use(struct InputhostInstance *ih);
void tst_use(struct InputhostInstance *ih) {
    nxrt_hid_attach(ih);
    nxrt_hid_press_plus();
    (void)nxrt_hid_pad_obj();
}
