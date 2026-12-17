// Boot and teardown of one game run. The window, settings, argument parsing and RomFS stay in the port (the
// on_boot stages are where it does them). SPDX-License-Identifier: MIT
#include "kernel/internal.h"

static void stage(int s) { if (nxrt_k.host.on_boot) nxrt_k.host.on_boot(nxrt_k.host.ctx, s); }

// The memory map a fresh boot starts with: the TLS region and each module's text / rodata / data.
static void kernel_start(void) {
    nxrt_region_add(LAY.tls_base, LAY.tls_size, 0xC, 3);
    uint32_t n;
    const NxrtModule *m = nxrt_modules(&n);
    for (uint32_t i = 0; i < n; i++, m++) {
        nxrt_region_add(m->base + m->text_off, m->ro_off - m->text_off, 3, 5);
        nxrt_region_add(m->base + m->ro_off, m->data_off - m->ro_off, 3, 1);
        nxrt_region_add(m->base + m->data_off, m->bytes - m->data_off, 4, 3);
    }
    nxrt_dump_start();
}

// main.npdm: the main thread's priority and stack size, the system resource size, and the program id (compared
// with the profile's title id: a mismatch is logged, not fatal).
static void read_npdm(const char *exefs, int *prio, uint32_t *stack_size) {
    char path[1100];
    snprintf(path, sizeof path, "%s/main.npdm", exefs);
    FILE *f = fopen(path, "rb");
    if (!f) return;
    uint8_t meta[0x80];
    if (fread(meta, 1, sizeof meta, f) == sizeof meta && !memcmp(meta, "META", 4)) {
        uint32_t v, aci_off;
        *prio = meta[0xE];
        memcpy(stack_size, meta + 0x1C, 4);
        memcpy(&v, meta + 0x14, 4);
        nxrt_set_system_resource_size(v);
        memcpy(&aci_off, meta + 0x70, 4);
        uint8_t aci[0x18];
        if (!fseek(f, (long)aci_off, SEEK_SET) && fread(aci, 1, sizeof aci, f) == sizeof aci && !memcmp(aci, "ACI0", 4)) {
            uint64_t id;
            memcpy(&id, aci + 0x10, 8);
            if (id != nxrt_k.prof.title_id)
                LOG("[boot] main.npdm program id %016llx is not the profile's title id %016llx\n", U(id), U(nxrt_k.prof.title_id));
        }
    }
    fclose(f);
}

NxrtErr nxrt_boot(const char *root) {
    const NxrtGame *p = &nxrt_k.prof;
    const NxrtHost *h = &nxrt_k.host;
    if (!nxrt_k.inited || !root) return NXRT_E_STATE;
    char exefs[1024], why[512];
    if (strlen(root) > 1000) return NXRT_E_ARG;
    snprintf(exefs, sizeof exefs, "%s/exefs", root);
    stage(NXRT_BOOT_BEFORE_LOAD);
    if (p->gamelib_name && !nxrt_gamelib_load(root, why, sizeof why)) FATAL("%s\n", why);
    NxrtErr e = nxrt_load(exefs);
    if (e) return e;
    nxrt_ident_log();
    stage(NXRT_BOOT_LOADED);
    kernel_start();
    stage(NXRT_BOOT_KERNEL_READY);

    uint32_t stack_size = 0x100000;
    int prio = 44;
    read_npdm(exefs, &prio, &stack_size);
    LOG("main thread: prio %d, stack 0x%x\n", prio, stack_size);

    // The entry: the profile's symbol, else the SDK start function in its 4- then its 5-argument form.
    uint32_t nargs = p->entry_nargs;
    uint64_t start = 0;
    // (32-bit guests: the same function with 32-bit handle and region arguments, mangled j instead of m)
    bool a32 = p->guest_bits == 32;
    if (p->entry_symbol) start = nxrt_symbol(p->entry_symbol);
    else if ((start = nxrt_symbol(a32 ? "_ZN2nn4init5StartEjjPFvvES2_" : "_ZN2nn4init5StartEmmPFvvES2_"))) nargs = 4;
    else if ((start = nxrt_symbol(a32 ? "_ZN2nn4init5StartEjjPFvvES2_S2_" : "_ZN2nn4init5StartEmmPFvvES2_S2_"))) nargs = 5;
    if (!start) { LOG("[boot] the entry function was not found\n"); return NXRT_E_NOT_FOUND; }
    NxrtThread *t = nxrt_main_thread_create(start, stack_size, prio);
    uint64_t args[5] = {nxrt_thread_handle(t), 0, 0, 0, 0};   // (thread handle, argument region, the port's callbacks)
    if (h->entry_args) h->entry_args(h->ctx, nxrt_thread_handle(t), nargs, args);
    e = nxrt_main_thread_run(t, args, nargs);
    if (!e) stage(NXRT_BOOT_MAIN_STARTED);
    return e;
}

// Stop every guest thread, run the reset hooks (per-boot host state: guest pointers, handles), reset the kernel,
// wipe guest memory. A quit that starts while threads are stopping ends the teardown there.
void nxrt_teardown(void (*idle)(void)) {
    const NxrtConfig *c = &nxrt_k.cfg;
    const NxrtHost *h = &nxrt_k.host;
    uint64_t t0 = nxrt_now();
    if (!nxrt_stop_threads(idle ? idle : c->idle)) return;
    uint32_t n = 0;
    for (uint32_t i = 0; i < c->nresets; i++)
        if (c->resets[i]) { c->resets[i](); n++; }
    nxrt_ipc_providers_reset();
    nxrt_reset();
    if (h->reset_guest && !h->reset_guest(h->ctx, LAY.guest_lo, LAY.guest_hi)) FATAL("cannot reset guest memory\n");
    LOG("[reboot] game torn down in %llums (%u reset hooks)\n", U((nxrt_now() - t0) / 1000000), n);
}
