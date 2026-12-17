// tools/sdkbind/thunk_gen.c: the A64 thunk of an SDK row, from its sig (nx_sdk_row.h grammar). The thunk is the
// body gen.py --hle gives the bound function: it reads the AAPCS64 argument registers from the Cpu, calls the slot's
// function with the slot's env first, and stores the result (w0 zero-extended, x0, or s0 / d0 with the rest of v0
// zero). SPDX-License-Identifier: MIT
#include <stdio.h>
#include <string.h>
#include "sdkbind.h"

uint64_t sb_hash(const char *s) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (; s && *s; s++) h = (h ^ (uint8_t)*s) * 0x100000001b3ull;
    return h;
}

void sb_sanitize(char *out, size_t cap, const char *sym) {
    size_t o = (size_t)snprintf(out, cap, "hle_");
    for (; *sym && o + 1 < cap; sym++, o++) {
        char ch = *sym;
        out[o] = ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_') ? ch : '_';
    }
    out[o < cap ? o : cap - 1] = 0;
}

#define APPEND(...) do { int k_ = snprintf(p + o, cap > o ? cap - o : 0, __VA_ARGS__); if (k_ < 0) return -1; o += (size_t)k_; } while (0)

int sb_variant_ok(const char *v, const char *id) {
    size_t n = strlen(id);
    if (!v || !n) return 0;
    for (const char *p = strchr(v, ':'); p; p = strchr(p, ',')) {   // (one variant per row: "name:id,id")
        p++;
        if (!strncmp(p, id, n) && (p[n] == 0 || p[n] == ',' || p[n] == ' ')) return 1;
    }
    return 0;
}

int sb_thunk(char *p, size_t cap, const char *mangled, const char *sig, uint32_t slot, int keep, int nodiff, char *why, size_t why_size) {
    size_t o = 0;
    // B (a row that can block): no code in the thunk. The row waits only inside the kernel's SVC entry (sys-host's
    // SyshostSync, filled by core/rt/bridge with nxrt_svc), which holds the unwind points and the core gate re-entry.
    const char *args = sig + (*sig == 'B');   // (t = this: a pointer in the next x register)
    char ptype[512] = "const struct NxSdkEnv *", call[512];
    snprintf(call, sizeof call, "%s", keep ? "(const struct NxSdkEnv *)env" : "s->env");
    size_t pt = strlen(ptype), cl = strlen(call);
    int nx = 0, nv = 0;
    for (const char *a = args; *a && *a != '>'; a++) {
        char ch = *a == 't' ? 'p' : *a;
        if (ch == 'p' || ch == 'l' || ch == 'i') {
            if (nx >= 8) { snprintf(why, why_size, "more than 8 integer arguments (stack arguments are not passed)"); return -1; }
            pt += (size_t)snprintf(ptype + pt, sizeof ptype - pt, ", %s", ch == 'i' ? "int32_t" : "uint64_t");
            cl += (size_t)snprintf(call + cl, sizeof call - cl, ch == 'i' ? ", (int32_t)c->x[%d]" : ", c->x[%d]", nx);
            nx++;
        } else if (ch == 'L') {
            nx += nx & 1;   // (a 128-bit argument starts at an even register)
            if (nx + 2 > 8) { snprintf(why, why_size, "a 128-bit argument past x7"); return -1; }
            pt += (size_t)snprintf(ptype + pt, sizeof ptype - pt, ", uint64_t, uint64_t");
            cl += (size_t)snprintf(call + cl, sizeof call - cl, ", c->x[%d], c->x[%d]", nx, nx + 1);
            nx += 2;
        } else if (ch == 'f' || ch == 'd') {
            if (nv >= 8) { snprintf(why, why_size, "more than 8 floating-point arguments"); return -1; }
            pt += (size_t)snprintf(ptype + pt, sizeof ptype - pt, ", %s", ch == 'f' ? "float" : "double");
            cl += (size_t)snprintf(call + cl, sizeof call - cl, ", sb_v%c(c, %d)", ch, nv);
            nv++;
        } else { snprintf(why, why_size, "sig letter '%c' unknown", ch); return -1; }
    }
    const char *gt = strchr(sig, '>');
    char res = gt ? gt[1] : 0;
    const char *rtype = !res ? "void" : res == 'i' ? "int32_t" : res == 'f' ? "float" : res == 'd' ? "double" : "uint64_t";
    char fn[600];
    sb_sanitize(fn, sizeof fn, mangled);
    APPEND("// %s  sig \"%s\"\n", mangled, sig);
    if (keep) {   // (a dual build: the row call in its own function, so the mode-F harness can run it on a copy)
        APPEND("void %s__lifted(Cpu *c);\n", fn);
        APPEND("static void sb_host_%u(Cpu *c, const void *env) {\n", slot);
        APPEND("    %s (*f)(%s) = (%s (*)(%s))nxglue_sdk_slots[%u].fn;\n", rtype, ptype, rtype, ptype, slot);
    } else {
        APPEND("void %s(Cpu *c) {\n    const NxrtSdkSlot *s = &nxglue_sdk_slots[%u];\n", fn, slot);
        APPEND("    %s (*f)(%s) = (%s (*)(%s))s->fn;\n", rtype, ptype, rtype, ptype);
    }
    if (!res) APPEND("    f(%s);\n", call);
    else if (res == 'i') APPEND("    c->x[0] = (uint32_t)f(%s);\n", call);
    else if (res == 'f' || res == 'd') APPEND("    sb_set_v0%c(c, f(%s));\n", res, call);
    else APPEND("    c->x[0] = f(%s);\n", call);
    APPEND("}\n");
    if (keep) {   // (skip: 1 = the lifted twin; NXRT_SDK_DIFF = both sides, compared: sdkdiff_rt.c)
        APPEND("void %s(Cpu *c) {\n    const NxrtSdkSlot *s = &nxglue_sdk_slots[%u];\n", fn, slot);
        if (nodiff) APPEND("    if (s->skip == 1) { %s__lifted(c); return; }\n", fn);
        else {
        APPEND("    if (s->skip) {\n        if (s->skip == 1) %s__lifted(c);\n", fn);
        APPEND("        else sb_diff(%u, \"%s\", '%c', c, sb_host_%u, %s__lifted);\n        return;\n    }\n", slot, mangled, res ? res : 'v', slot, fn);
        }
        APPEND("    sb_host_%u(c, s->env);\n}\n", slot);
    }
    return o < cap ? 0 : -1;
}
