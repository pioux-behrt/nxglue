// What the bridge's files share (not installed). SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "audiohost.h"
uint32_t nxrt_bridge__event_create(uint32_t *readable);   // hos.c's event table (both modules' events, one boot)
void nxrt_bridge__event_signal(uint32_t id);
void nxrt_bridge__set_audio(AudiohostInstance *a);        // audio.c -> hos.c: handed to sys-host at its create
// (core/rt kernel, src/kernel/handle.c; not in the installed API) does guest handle h still name the event or shared
// memory block obj? false once the guest closed it (the number may name another object by then)
bool nxrt__host_obj_named(const void *obj, uint32_t h);
void nxrt__host_handle_close_if(const void *obj, uint32_t h);   // closes h if it names obj (no IPC drain)
uint64_t nxrt_bridge__events_live(void);                   // (tests) events in the table now
int nxrt__mem_copy(uint64_t addr, void *buf, uint64_t n, int write);   // (src/kernel/mem.c) 0 ok, -1 unmapped, -2 perm/code
const char *nxrt_bridge__settings_prefix(void);           // hos.c: the hos bridge config's prefix (NULL before init)
void nxrt_bridge__audio_before_request(const char *object, uint32_t cmd);   // audio.c: run by hos.c before the port's hook
void nxrt_bridge__set_audio_hook(void (*fn)(const char *object, uint32_t cmd));   // audio.c -> hos.c (NULL: none)
