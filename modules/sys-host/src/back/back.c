// src/back/back.c: the default back-end set. SPDX-License-Identifier: MIT
#include <stdatomic.h>
#include <string.h>
#include "syshost_back.h"

static SyshostBackSink null_sink;
static SyshostBackFontOs os_fonts;
static atomic_int init_state;   // 0 not started, 1 one thread is filling the statics, 2 ready

void syshost__back_default(SyshostBack *out) {
    if (atomic_load(&init_state) != 2) {
        if (atomic_exchange(&init_state, 1) == 0) {
            syshost__back_sink_null(&null_sink);
            syshost__back_font_os_init(&os_fonts, NULL);
            atomic_store(&init_state, 2);
        } else {
            while (atomic_load(&init_state) != 2) {}
        }
    }
    memset(out, 0, sizeof *out);
    out->clock = syshost__back_clock_posix();
    out->sink = &null_sink;
    out->fonts = &os_fonts.src;
}
