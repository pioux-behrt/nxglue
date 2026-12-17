// tools/gamebuild/cpuprobe.h: the on-device CPU probe for the game code build (owner 11-25: "an optimized -march
// ... via probe prior to generation / compiling", "it should be on the machine playing the game"). SPDX-License-Identifier: MIT
//
// The probe runs on the player's machine, before the build. It reads only facts the OS gives every program:
//   aarch64  getauxval(AT_HWCAP / AT_HWCAP2) = the features the kernel lets user code run on EVERY core (Linux keeps
//            the system-wide safe set: on big.LITTLE it is already the intersection of the cores), and the MIDR of
//            every core (sysfs regs/identification/midr_el1, else /proc/cpuinfo) for the tune (= the biggest core).
//   x86_64   cpuid (+ xgetbv: the OS saves the AVX / AVX-512 state) -> the x86-64-v2/v3/v4 level and vendor:family:model.
// Per OS (windows-android plan P3): Linux and Android take the aarch64 path (getauxval: bionic has it; an Android app may
// not read the sysfs MIDR files, so /proc/cpuinfo decides the cores there); x86_64 on Linux and Windows is the same
// CPUID + XGETBV code (Windows saves the AVX / AVX-512 state like Linux; XGETBV says which). Windows on ARM and macOS:
// no probe yet = the generic build (the profile's own flags).
// Canonical probe string (one line, sorted, parseable back; NXGLUE_DEBUG_TEST=gamebuild.cpu_probe overrides it for tests):
//   aarch64 cores=41:d05*4,41:d0b*4 hw=aes,asimd,...
//   x86_64 cpu=AuthenticAMD:25:80 level=v3 hw=avx,avx2,...
// The probe -> flags mapping is DATA, the builder's cpumap.tsv (shipped next to bin/, never fetched):
//   feat  aarch64 <hwcap name> <zig cc feature>    a feature the flags may switch on when the machine has it
//   core  <arch> <id> <clang cpu> <rank>           a known core (aarch64 id 41:d0b; x86 Vendor:family:model-model)
//   use   <arch> <features|level|tune> ...         what the policy applies (decided by measurement; none = generic)
//         x86_64 `level` = the highest of v2/v3/v4 the probe found; v4 (AVX-512 F/BW/CD/DQ/VL) only when the OS saves
//         the ZMM state too (XCR0 bits 1,2,5,6,7; owner 11-25 m62: v4 autodetected for game code only). `maxlevel=vN`
//         on the use line caps it (e.g. maxlevel=v3 keeps v4 opt-in: a map without the cap opts in).
// Unknown core (any core not in the table) or no `use` line: the generic build (the profile's own flags).
// The flags only ever switch on features the probe found, and <lib>.cpu records them ("needs"), so the launcher's
// check (gamebuild --check-cpu <lib>) refuses a library built for features this machine lacks.
// zig cc 0.17.0 reads -mtune=X as -mcpu=X (it switches X's features on: VERIFIED 11-25, research/cpu-probe-20261125.md),
// so the tune goes to clang directly: -Xclang -tune-cpu -Xclang <cpu>.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nxglue_debug.h"
#if defined(__aarch64__) && defined(__linux__)
#include <sys/auxv.h>
#include <unistd.h>
#endif
#if defined(__x86_64__)
#include <cpuid.h>
#endif

typedef struct {
    char arch[16];
    char probe[2048];  // canonical probe string
    char flags[768];   // the mapped compile flags ("" = generic)
    char needs[768];   // what those flags need (aarch64: hwcap names; x86: level=vN), comma separated
    char tune[64];     // the tune cpu or ""
    char why[256];     // why generic / what was picked
} CpuPick;

static bool cp_has_tok(const char *list, const char *w) {  // comma-separated list
    size_t n = strlen(w);
    for (const char *p = list; p && *p;) {
        const char *e = strchr(p, ',');
        size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l == n && !strncmp(p, w, n)) return true;
        p = e ? e + 1 : NULL;
    }
    return false;
}
static int cp_cmp(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }
static inline void cp_join_sorted(char **v, int n, char *out, size_t on) {
    qsort(v, (size_t)n, sizeof *v, cp_cmp);
    size_t l = 0;
    out[0] = 0;
    for (int i = 0; i < n; i++)
        if (!i || strcmp(v[i], v[i - 1])) l += (size_t)snprintf(out + l, l < on ? on - l : 0, "%s%s", l ? "," : "", v[i]);
}
// value of key=... in a probe string ("" if absent)
static void cp_field(const char *probe, const char *key, char *out, size_t n) {
    out[0] = 0;
    size_t kl = strlen(key);
    for (const char *p = probe; p && *p; p = strchr(p, ' ') ? strchr(p, ' ') + 1 : NULL) {
        if (!strncmp(p, key, kl) && p[kl] == '=') {
            const char *v = p + kl + 1, *e = strchr(v, ' ');
            size_t l = e ? (size_t)(e - v) : strlen(v);
            if (l >= n) l = n - 1;
            memcpy(out, v, l), out[l] = 0;
            return;
        }
    }
}

#if defined(__aarch64__) && defined(__linux__)
static const char *const CP_HWCAP[32] = {"fp", "asimd", "evtstrm", "aes", "pmull", "sha1", "sha2", "crc32", "atomics",
    "fphp", "asimdhp", "cpuid", "asimdrdm", "jscvt", "fcma", "lrcpc", "dcpop", "sha3", "sm3", "sm4", "asimddp", "sha512",
    "sve", "asimdfhm", "dit", "uscat", "ilrcpc", "flagm", "ssbs", "sb", "paca", "pacg"};
static const char *const CP_HWCAP2[17] = {"dcpodp", "sve2", "sveaes", "svepmull", "svebitperm", "svesha3", "svesm4",
    "flagm2", "frint", "svei8mm", "svef32mm", "svef64mm", "svebf16", "i8mm", "bf16", "dgh", "rng"};
#endif

static void cp_probe_host(char *out, size_t n) {
    out[0] = 0;
#if defined(__aarch64__) && defined(__linux__)
    // cores: MIDR of every core
    char *ids[1024];
    int nid = 0;
    for (int c = 0; c < 1024; c++) {
        char p[128], b[64];
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d", c);
        if (access(p, F_OK) != 0) break;
        snprintf(p, sizeof p, "/sys/devices/system/cpu/cpu%d/regs/identification/midr_el1", c);
        FILE *f = fopen(p, "r");
        if (!f) { nid = -1; break; }  // (an offline core or an old kernel: /proc/cpuinfo below)
        unsigned long long m = 0;
        if (fgets(b, sizeof b, f)) m = strtoull(b, NULL, 0);
        fclose(f);
        char t[16];
        snprintf(t, sizeof t, "%02llx:%03llx", (m >> 24) & 0xff, (m >> 4) & 0xfff);
        ids[nid++] = strdup(t);
    }
    if (nid <= 0) {  // /proc/cpuinfo (online cores only)
        for (int i = 0; i < nid && nid > 0; i++) free(ids[i]);  // (never: nid <= 0 here)
        nid = 0;
        FILE *f = fopen("/proc/cpuinfo", "r");
        char line[512];
        unsigned impl = 0;
        while (f && fgets(line, sizeof line, f) && nid < 1024) {
            if (!strncmp(line, "CPU implementer", 15)) impl = (unsigned)strtoul(strchr(line, ':') + 1, NULL, 0);
            else if (!strncmp(line, "CPU part", 8)) {
                char t[16];
                snprintf(t, sizeof t, "%02x:%03lx", impl & 0xff, strtoul(strchr(line, ':') + 1, NULL, 0) & 0xfff);
                ids[nid++] = strdup(t);
            }
        }
        if (f) fclose(f);
    }
    qsort(ids, (size_t)nid, sizeof *ids, cp_cmp);
    char cores[512] = "";
    size_t l = 0;
    for (int i = 0; i < nid;) {
        int j = i;
        while (j < nid && !strcmp(ids[j], ids[i])) j++;
        l += (size_t)snprintf(cores + l, l < sizeof cores ? sizeof cores - l : 0, "%s%s*%d", l ? "," : "", ids[i], j - i);
        i = j;
    }
    for (int i = 0; i < nid; i++) free(ids[i]);
    char *hw[64];
    int nh = 0;
    unsigned long h1 = getauxval(AT_HWCAP), h2 = getauxval(AT_HWCAP2);
    for (int b = 0; b < 32; b++) if (h1 & (1ul << b)) hw[nh++] = (char *)CP_HWCAP[b];
    for (int b = 0; b < 17; b++) if (h2 & (1ul << b)) hw[nh++] = (char *)CP_HWCAP2[b];
    char hws[1024];
    cp_join_sorted(hw, nh, hws, sizeof hws);
    snprintf(out, n, "aarch64 cores=%s hw=%s", cores[0] ? cores : "unknown", hws);
#elif defined(__x86_64__)
    unsigned a = 0, b = 0, c = 0, d = 0, mx = 0, emx = 0;
    __get_cpuid(0, &mx, &b, &c, &d);
    char vendor[13];
    memcpy(vendor, &b, 4), memcpy(vendor + 4, &d, 4), memcpy(vendor + 8, &c, 4), vendor[12] = 0;
    unsigned c1 = 0, d1 = 0, b7 = 0, ce = 0, fam = 0, model = 0;
    if (__get_cpuid(1, &a, &b, &c1, &d1)) {
        fam = (a >> 8) & 0xf, model = (a >> 4) & 0xf;
        if (fam == 0xf) fam += (a >> 20) & 0xff;
        if (fam == 6 || fam >= 0xf) model += ((a >> 16) & 0xf) << 4;
    }
    if (mx >= 7) __cpuid_count(7, 0, a, b7, c, d);
    __get_cpuid(0x80000000, &emx, &b, &c, &d);
    if (emx >= 0x80000001) __get_cpuid(0x80000001, &a, &b, &ce, &d);
    unsigned long long xcr0 = 0;
    if (c1 & (1u << 27)) { unsigned lo, hi; __asm__ volatile("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0)); xcr0 = ((unsigned long long)hi << 32) | lo; }
    bool ymm = (xcr0 & 6) == 6, zmm = (xcr0 & 0xe6) == 0xe6;
    char *hw[32];
    int nh = 0;
#define H(cond, name) if (cond) hw[nh++] = (char *)name
    H(c1 & 1u, "sse3"); H(c1 & (1u << 9), "ssse3"); H(c1 & (1u << 19), "sse4_1"); H(c1 & (1u << 20), "sse4_2");
    H(c1 & (1u << 23), "popcnt"); H(c1 & (1u << 13), "cx16"); H(ce & 1u, "lahf"); H(c1 & (1u << 22), "movbe");
    H(ce & (1u << 5), "lzcnt"); H(b7 & (1u << 3), "bmi1"); H(b7 & (1u << 8), "bmi2");
    H(ymm && (c1 & (1u << 28)), "avx"); H(ymm && (b7 & (1u << 5)), "avx2"); H(ymm && (c1 & (1u << 12)), "fma");
    H(ymm && (c1 & (1u << 29)), "f16c");
    H(zmm && (b7 & (1u << 16)), "avx512f"); H(zmm && (b7 & (1u << 30)), "avx512bw"); H(zmm && (b7 & (1u << 28)), "avx512cd");
    H(zmm && (b7 & (1u << 17)), "avx512dq"); H(zmm && (b7 & (1u << 31)), "avx512vl");
#undef H
    char hws[512];
    cp_join_sorted(hw, nh, hws, sizeof hws);
    static const char *const V2[] = {"sse3", "ssse3", "sse4_1", "sse4_2", "popcnt", "cx16", "lahf", NULL};
    static const char *const V3[] = {"avx", "avx2", "bmi1", "bmi2", "f16c", "fma", "lzcnt", "movbe", NULL};
    static const char *const V4[] = {"avx512f", "avx512bw", "avx512cd", "avx512dq", "avx512vl", NULL};
    int lvl = 1;
    const char *const *L[] = {V2, V3, V4};
    for (int k = 0; k < 3 && lvl == k + 1; k++) {
        bool all = true;
        for (int i = 0; L[k][i]; i++) all = all && cp_has_tok(hws, L[k][i]);
        if (all) lvl = k + 2;
    }
    snprintf(out, n, "x86_64 cpu=%s:%u:%u level=v%d hw=%s", vendor, fam, model, lvl, hws);
#else
    snprintf(out, n, "unknown");
#endif
}

// ---- THE CPU support floor (owner 11-27: "the launcher / generator should fail with error if attempted on arm8.0 or
// older machine, and also x86 v2 or older"; no fallback). ONE table: gamebuild (exit 8) and the library launcher
// (nxcpu, which includes this header) refuse with the same check and the same message. Probe hw names (cp_probe_host).
// x86_64 = x86-64-v3 (the V2 + V3 sets above; AVX/AVX2/FMA/F16C only count when XCR0 saves YMM).
// aarch64 = ARMv8.2 + LSE, CRC, RDM, RCpc, dot product, FP16. aes/sha2 are NOT floor (optional per probe).
#define CP_FLOOR_X86 "sse3,ssse3,sse4_1,sse4_2,popcnt,cx16,lahf,avx,avx2,bmi1,bmi2,f16c,fma,lzcnt,movbe"
#define CP_FLOOR_A64 "atomics,crc32,asimdrdm,lrcpc,asimddp,fphp,asimdhp"
#define CP_FLOOR_X86_NAME "x86-64-v3"
#define CP_FLOOR_A64_NAME "armv8.2-a+lse+crc+rdm+rcpc+dotprod+fp16"
// The floor as compile flags (owner 11-27: "even cross compiling we don't have to pick generic"): every build of lifted
// code with no on-device probe (make on the buildbox, cross builds, gate and canary builds, gamebuild --cpu generic
// with a profile written by mk) targets the floor, never generic / plain armv8-a. rcpc is required of the machine but
// stays OUT of the flags: +rcpc turns the guest's LDAR (cpu.h acquire loads) into LDAPR (RCpc), guest-visible.
// clang spelling; gamebuild turns -march= into zig's -mcpu= form. mk/guestlifter.mk reads these two lines
// (GUESTLIFTER_FLOOR_CFLAGS_X86 / _A64, GUESTLIFTER_GENARCH): one table for the refusal and the flags.
#define CP_FLOOR_X86_CFLAGS "-march=x86-64-v3"
#define CP_FLOOR_A64_CFLAGS "-march=armv8.2-a+lse+crc+rdm+dotprod+fp16"
// the same in zig cc's spelling (owner 11-27: zig for all builds; zig rejects -march=armv8.2-a, clang rejects these)
#define CP_FLOOR_X86_ZIGFLAGS "-mcpu=x86_64_v3"
#define CP_FLOOR_A64_ZIGFLAGS "-mcpu=generic+v8_2a+lse+crc+rdm+dotprod+fullfp16"
// true = at or above the floor (or an arch with no floor). Else missing = comma list of absent names, and msg (if
// given) = the one shared message: "this CPU is below the nxglue floor (<floor>): missing <list>".
static bool cp_floor_met(const char *probe, char *missing, size_t n, char *msg, size_t mn) {
    char arch[16] = "", hw[1024];
    sscanf(probe, "%15s", arch);
    cp_field(probe, "hw", hw, sizeof hw);
    const char *fl = !strcmp(arch, "x86_64") ? CP_FLOOR_X86 : !strcmp(arch, "aarch64") ? CP_FLOOR_A64 : NULL;
    const char *nm = !strcmp(arch, "x86_64") ? CP_FLOOR_X86_NAME : CP_FLOOR_A64_NAME;
    missing[0] = 0;
    if (msg && mn) msg[0] = 0;
    if (!fl) return true;
    char b[256];
    snprintf(b, sizeof b, "%s", fl);
    for (char *s = NULL, *t = strtok_r(b, ",", &s); t; t = strtok_r(NULL, ",", &s))
        if (!cp_has_tok(hw, t)) { size_t l = strlen(missing); snprintf(missing + l, n > l ? n - l : 0, "%s%s", l ? "," : "", t); }
    if (!missing[0]) return true;
    if (msg && mn) snprintf(msg, mn, "this CPU is below the nxglue floor (%s): missing %s", nm, missing);
    return false;
}

static void cp_probe(char *out, size_t n) {
    const char *e = nxglue_getenv("NXGLUE_DEBUG_TEST:gamebuild.cpu_probe");  // (tests, and a player's override)
    if (e && *e) snprintf(out, n, "%s", e);
    else cp_probe_host(out, n);
}

// probe -> flags with the map. zig: true = zig cc feature syntax (the only one the map carries)
static void cp_pick(const char *probe, const char *map_path, bool zig, CpuPick *r) {
    memset(r, 0, sizeof *r);
    snprintf(r->probe, sizeof r->probe, "%s", probe);
    sscanf(probe, "%15s", r->arch);
    if (!zig) { snprintf(r->why, sizeof r->why, "generic: the compiler is not zig cc"); return; }
    FILE *f = fopen(map_path, "r");
    if (!f) { snprintf(r->why, sizeof r->why, "generic: no cpu map (%s)", map_path); return; }
    char hw[1024], cores[512], cpu[128], level[8];
    cp_field(probe, "hw", hw, sizeof hw), cp_field(probe, "cores", cores, sizeof cores);
    cp_field(probe, "cpu", cpu, sizeof cpu), cp_field(probe, "level", level, sizeof level);
    bool use_feat = false, use_level = false, use_tune = false, any_use = false;
    int maxlv = 99;
    char feats[768] = "", needs[768] = "", tune[64] = "", unknown[64] = "";
    int best = -1, ncore_known = 0, ncore = 0;
    // which cores do we know: count per probe core id
    char cl[512];
    snprintf(cl, sizeof cl, "%s", cores);
    char *ids[64];
    int nids = 0;
    for (char *s = NULL, *t = strtok_r(cl, ",", &s); t && nids < 64; t = strtok_r(NULL, ",", &s)) {
        char *st = strchr(t, '*');
        if (st) *st = 0;
        ids[nids++] = t;
    }
    bool known[64] = {0};
    char line[512], lvflags[8][128];
    memset(lvflags, 0, sizeof lvflags);
    while (fgets(line, sizeof line, f)) {
        char k[16], a[16], x[128] = "", y[128] = "", z[32] = "";
        if (line[0] == '#' || sscanf(line, "%15s %15s %127s %127s %31s", k, a, x, y, z) < 3) continue;
        if (strcmp(a, r->arch)) continue;
        if (!strcmp(k, "use")) {
            any_use = true;
            for (char *s = NULL, *t = strtok_r(line + strlen(k) + strlen(a) + 2, " \t\r\n", &s); t; t = strtok_r(NULL, " \t\r\n", &s))
                use_feat |= !strcmp(t, "features"), use_level |= !strcmp(t, "level"), use_tune |= !strcmp(t, "tune"),
                maxlv = !strncmp(t, "maxlevel=v", 10) && atoi(t + 10) >= 1 ? atoi(t + 10) : maxlv;
        } else if (!strcmp(k, "levelflags")) {  // levelflags <arch> vN <flags...>: added when the pick is that level
            int lv = x[0] == 'v' ? atoi(x + 1) : 0;
            if (lv >= 1 && lv < 8) {
                char *p = strstr(line, x) + strlen(x);
                p += strspn(p, " \t");
                snprintf(lvflags[lv], sizeof lvflags[lv], "%.*s", (int)strcspn(p, "\r\n"), p);
            }
        } else if (!strcmp(k, "feat") && y[0] && cp_has_tok(hw, x)) {
            size_t l = strlen(feats);
            snprintf(feats + l, sizeof feats - l, "+%s", y);
            l = strlen(needs);
            snprintf(needs + l, sizeof needs - l, "%s%s", l ? "," : "", x);
        } else if (!strcmp(k, "core") && y[0]) {
            int rank = atoi(z);
            if (!strcmp(r->arch, "aarch64")) {
                for (int i = 0; i < nids; i++)
                    if (!strcmp(ids[i], x)) { if (!known[i]) known[i] = true, ncore_known++; if (rank > best) best = rank, snprintf(tune, sizeof tune, "%s", y); }
            } else {  // x86: Vendor:family:model-model
                char v[32], vv[32];
                unsigned fa = 0, m0 = 0, m1 = 0, pf = 0, pm = 0;
                if (sscanf(x, "%31[^:]:%u:%u-%u", v, &fa, &m0, &m1) == 4 && sscanf(cpu, "%31[^:]:%u:%u", vv, &pf, &pm) == 3 &&
                    !strcmp(v, vv) && fa == pf && pm >= m0 && pm <= m1 && rank > best)
                    best = rank, snprintf(tune, sizeof tune, "%s", y);
            }
        }
    }
    fclose(f);
    if (!strcmp(r->arch, "aarch64")) {
        ncore = nids;
        for (int i = 0; i < nids; i++) if (!known[i]) { snprintf(unknown, sizeof unknown, "%s", ids[i]); break; }
    }
    if (!any_use) { snprintf(r->why, sizeof r->why, "generic: the map has no policy for %s", r->arch); return; }
    if (!strcmp(r->arch, "aarch64")) {
        if (ncore == 0 || ncore_known < ncore) { snprintf(r->why, sizeof r->why, "generic: unknown core %s", unknown[0] ? unknown : "(none read)"); return; }
        if (use_feat && feats[0]) snprintf(r->flags, sizeof r->flags, "-mcpu=generic%s", feats), snprintf(r->needs, sizeof r->needs, "%s", needs);
        else snprintf(r->flags, sizeof r->flags, "-mcpu=generic");
    } else if (!strcmp(r->arch, "x86_64")) {
        if (best < 0) { snprintf(r->why, sizeof r->why, "generic: unknown cpu %s", cpu); return; }
        int lv = level[0] == 'v' ? atoi(level + 1) : 1;
        if (lv > maxlv) lv = maxlv;
        if (use_level && lv >= 2) {
            snprintf(r->flags, sizeof r->flags, "-mcpu=x86_64_v%d%s%s", lv, lv < 8 && lvflags[lv][0] ? " " : "", lv < 8 ? lvflags[lv] : "");
            snprintf(r->needs, sizeof r->needs, "level=v%d", lv);
        }
        else snprintf(r->flags, sizeof r->flags, "-mcpu=x86_64");
    } else { snprintf(r->why, sizeof r->why, "generic: arch %s", r->arch); return; }
    if (use_tune && tune[0]) {
        size_t l = strlen(r->flags);
        snprintf(r->flags + l, sizeof r->flags - l, " -Xclang -tune-cpu -Xclang %s", tune);
        snprintf(r->tune, sizeof r->tune, "%s", tune);
    }
    snprintf(r->why, sizeof r->why, "probed:%s%s%s", use_feat || use_level ? " features" : "", use_tune && tune[0] ? " tune=" : "", use_tune ? tune : "");
}

// does this machine (probe) have every need? x86: level=vN <= the probe's level
static bool cp_needs_met(const char *probe, const char *needs, char *missing, size_t mn) {
    char hw[1024], level[8];
    cp_field(probe, "hw", hw, sizeof hw), cp_field(probe, "level", level, sizeof level);
    missing[0] = 0;
    char nb[768];
    snprintf(nb, sizeof nb, "%s", needs);
    for (char *s = NULL, *t = strtok_r(nb, ",", &s); t; t = strtok_r(NULL, ",", &s)) {
        bool ok = !strncmp(t, "level=v", 7) ? (level[0] == 'v' && atoi(level + 1) >= atoi(t + 7)) : cp_has_tok(hw, t);
        if (!ok) { size_t l = strlen(missing); snprintf(missing + l, mn > l ? mn - l : 0, "%s%s", l ? "," : "", t); }
    }
    return !missing[0];
}
