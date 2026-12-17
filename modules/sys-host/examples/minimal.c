// SPDX-License-Identifier: MIT
// examples/minimal.c: sys-host used alone (no gfx-host, no input-host, no core/rt). Link libsyshost.a (and -lpthread -lm).
// A port gives sys-host a host table (guest memory, events, fatal), creates an instance, then forwards the guest's
// service calls: syshost_service_open(name) -> an object id, syshost_object_request(object, req, resp) per command.
// Services that sys-host does not implement answer 0 from service_open: the port keeps its own handler for those.
// This program has no guest: it makes an instance with a tiny host table and asks for one service name.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "syshost.h"

static void host_log(void *ctx, int level, const char *msg) { (void)ctx; if (level <= 1) fprintf(stderr, "syshost: %s\n", msg); }
static void host_fatal(void *ctx, const char *msg) { (void)ctx; fprintf(stderr, "syshost fatal: %s\n", msg); exit(2); }
static void *host_alloc(void *ctx, uint64_t size, uint64_t align, uint64_t *guest_addr) {
    (void)ctx; (void)align; void *p = calloc(1, size ? size : 1); *guest_addr = (uint64_t)(uintptr_t)p; return p;   // flat "guest": addr == pointer
}
static void host_free(void *ctx, uint64_t a) { (void)ctx; free((void *)(uintptr_t)a); }
static void *host_g2h(void *ctx, uint64_t a, uint64_t size, int write) { (void)ctx; (void)size; (void)write; return (void *)(uintptr_t)a; }

int main(void) {
    SyshostHost h;
    memset(&h, 0, sizeof h);
    h.size = (uint32_t)sizeof h; h.abi = NXGLUE_ABI;
    h.log = host_log; h.fatal = host_fatal;
    h.guest_alloc = host_alloc; h.guest_free = host_free; h.g2h = host_g2h;
    SyshostConfig c;
    memset(&c, 0, sizeof c);
    c.size = (uint32_t)sizeof c; c.abi = NXGLUE_ABI; c.host = &h;
    c.guest_abi = SYSHOST_GUEST_LP64;   // NULL audio_sink: silent, real-time pacing
    SyshostInstance *inst = NULL;
    int r = syshost_create(&c, &inst);
    if (r != 0 || !inst) { fprintf(stderr, "example: syshost_create: %s\n", syshost_result_name(r)); return 1; }
    printf("example: %s\n", syshost_version_string());
    printf("example: service \"pl:u\" -> object %u\n", syshost_service_open(inst, "pl:u"));
    syshost_destroy(inst);
    return 0;
}
