// sys-host setup engine: device facts, browser roots, folder listing, dump validation, the auto-scan.
// SPDX-License-Identifier: MIT
#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "nxplat_thread.h"   // (shared/plat)
#include "nxplat_time.h"
#include "nxplat_fs.h"
#include "setup_int.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }
static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }

// ---- facts (device facts only: never a board or port name)
void su_facts(const SyshostSetupCfg *cfg, const char *data_dir, SuFacts *f) {
    const SyshostSetupFacts *o = cfg ? cfg->facts : NULL;
    memset(f, 0, sizeof *f);
    f->cores = o && o->cores ? o->cores : (uint32_t)nxplat_cpu_count();
    if (o && o->mem_available_mb) f->mem_mb = o->mem_available_mb;
    else {
        FILE *m = fopen("/proc/meminfo", "r");
        char line[128];
        unsigned long long kb;
        while (m && fgets(line, sizeof line, m)) if (sscanf(line, "MemAvailable: %llu kB", &kb) == 1) f->mem_mb = kb / 1024;
        if (m) fclose(m);
    }
    if (o && o->disk_free_bytes) f->disk_free = o->disk_free_bytes;
    else { long long fb = data_dir ? nxplat_fs_free_bytes(data_dir) : -1; if (fb >= 0) f->disk_free = (uint64_t)fb; }
    if (o && o->temp_c != 0) f->temp_c = o->temp_c;
    else {
        f->temp_c = -1000;
        for (int z = 0; z < 32; z++) {
            char p[96];
            snprintf(p, sizeof p, "/sys/class/thermal/thermal_zone%d/temp", z);
            FILE *t = fopen(p, "r");
            if (!t) continue;
            long mc;
            if (fscanf(t, "%ld", &mc) == 1 && mc / 1000 > f->temp_c) f->temp_c = (int32_t)(mc / 1000);
            fclose(t);
        }
    }
    if (o && o->has_fan) f->has_fan = 1;
    else if (!o) {
        DIR *d = opendir("/sys/class/hwmon");
        struct dirent *e;
        while (d && (e = readdir(d)) && !f->has_fan) {
            char p[300];
            snprintf(p, sizeof p, "/sys/class/hwmon/%s/fan1_input", e->d_name);
            if (is_file(p)) f->has_fan = 1;
        }
        if (d) closedir(d);
    }
}
// jobs = min(cores, (MemAvailable - 1.5 GB) / job RAM), at most 4 without a fan; quiet: half the cores; fastest: all
// the cores RAM allows. The tool lowers it further when it gets hot (S3).
uint32_t su_jobs(const SuFacts *f, int mode, uint32_t job_mb) {
    uint32_t j = f->cores ? f->cores : 1;
    if (mode == 1) j = j / 2 ? j / 2 : 1;
    if (mode == 0 && !f->has_fan && j > 4) j = 4;
    if (!job_mb) job_mb = 900;
    if (f->mem_mb) {
        uint64_t ram = f->mem_mb > 1536 ? (f->mem_mb - 1536) / job_mb : 0;
        if (ram < j) j = (uint32_t)(ram ? ram : 1);
    }
    return j ? j : 1;
}

// ---- roots
static int add_root(SuRoot *out, int n, int cap, const char *path, const char *label, int removable) {
    if (n >= cap || !path || !path[0] || !is_dir(path)) return n;
    char rp[SU_PATH];
    if (!nxplat_fs_realpath(path, rp, sizeof rp)) snprintf(rp, sizeof rp, "%s", path);
    for (int i = 0; i < n; i++) if (!strcmp(out[i].path, rp)) return n;
    snprintf(out[n].path, sizeof out[n].path, "%s", rp);
    snprintf(out[n].label, sizeof out[n].label, "%s", label ? label : rp);
    out[n].removable = removable;
    return n + 1;
}
static void unescape(char *s) {   // mountinfo octal escapes (\040 = space)
    char *w = s;
    for (char *r = s; *r; r++) {
        if (r[0] == '\\' && isdigit((unsigned char)r[1]) && isdigit((unsigned char)r[2]) && isdigit((unsigned char)r[3])) {
            *w++ = (char)((r[1] - '0') * 64 + (r[2] - '0') * 8 + (r[3] - '0'));
            r += 3;
        } else *w++ = *r;
    }
    *w = 0;
}
static int removable_dev(const char *sys_block, const char *src) {
    if (strncmp(src, "/dev/", 5)) return 0;
    char dev[64];
    snprintf(dev, sizeof dev, "%s", src + 5);
    char p[SU_PATH + 96];
    // the whole disk of a partition: sdb1 -> sdb, mmcblk0p1 -> mmcblk0, nvme0n1p2 -> nvme0n1
    for (int pass = 0; pass < 2; pass++) {
        snprintf(p, sizeof p, "%s/%s/removable", sys_block, dev);
        FILE *f = fopen(p, "r");
        if (f) { int r = fgetc(f) == '1'; fclose(f); return r; }
        size_t l = strlen(dev);
        while (l && isdigit((unsigned char)dev[l - 1])) dev[--l] = 0;
        if (l > 1 && dev[l - 1] == 'p' && isdigit((unsigned char)dev[l - 2])) dev[--l] = 0;
    }
    return 0;
}
int su_mounts(const char *mountinfo, const char *sys_block, SuRoot *out, int cap) {
    static const char *const real[] = {"vfat", "exfat", "ntfs", "ntfs3", "fuseblk", "ext4", "ext3", "f2fs", "btrfs", "xfs", "nfs", "nfs4", "cifs", "smb3", NULL};
    static const char *const skip[] = {"/proc", "/sys", "/dev", "/run", "/boot", "/snap", "/var/lib", "/etc", "/usr", NULL};
    FILE *f = fopen(mountinfo ? mountinfo : "/proc/self/mountinfo", "r");
    if (!f) return 0;
    char line[2048];
    int n = 0;
    while (fgets(line, sizeof line, f) && n < cap) {
        char mp[SU_PATH], fs[64], src[256];
        // id parent maj:min root mountpoint options ... - fstype source superoptions
        char *dash = strstr(line, " - ");
        if (!dash || sscanf(line, "%*s %*s %*s %*s %511s", mp) != 1 || sscanf(dash + 3, "%63s %255s", fs, src) != 2) continue;
        unescape(mp);
        int ok = 0;
        for (int i = 0; real[i]; i++) if (!strcmp(fs, real[i])) ok = 1;
        if (!ok || !strcmp(mp, "/")) continue;
        for (int i = 0; skip[i]; i++) {
            size_t l = strlen(skip[i]);
            if (!strncmp(mp, skip[i], l) && (mp[l] == 0 || mp[l] == '/') && strncmp(mp, "/run/media", 10)) ok = 0;
        }
        if (!ok) continue;
        int rem = removable_dev(sys_block ? sys_block : "/sys/block", src);
        const char *base = strrchr(mp, '/');
        char label[64];
        snprintf(label, sizeof label, "%s%s", base && base[1] ? base + 1 : mp, rem ? " (USB)" : "");
        n = add_root(out, n, cap, mp, label, rem);
    }
    fclose(f);
    return n;
}
// Steam: the install folders as they really are (~/.steam/steam is a symlink to ~/.local/share/Steam; the Flatpak build keeps its own under
// ~/.var/app/com.valvesoftware.Steam), then every library folder steamapps/libraryfolders.vdf names (an SD card, a second drive). A dump
// kept in the Steam tree is then one press away, with no need for the hidden-folders toggle.
static int steam_roots(SuRoot *out, int n, int cap, const char *home) {
    static const char *const rel[] = {".steam/steam", ".steam/root", ".local/share/Steam", ".var/app/com.valvesoftware.Steam/.local/share/Steam",
                                      ".var/app/com.valvesoftware.Steam/.steam/steam", ".var/app/com.valvesoftware.Steam/data/Steam", NULL};
    char inst[6][SU_PATH];
    int ni = 0;
    for (int i = 0; rel[i] && ni < 6; i++) {
        char p[SU_PATH];
        snprintf(p, sizeof p, "%s/%s", home, rel[i]);
        char real[SU_PATH];
        if (!nxplat_fs_realpath(p, real, sizeof real)) continue;
        int dup = 0;
        for (int k = 0; k < ni; k++) if (!strcmp(inst[k], real)) dup = 1;
        if (!dup && is_dir(real)) snprintf(inst[ni++], SU_PATH, "%s", real);
    }
    for (int i = 0; i < ni; i++) n = add_root(out, n, cap, inst[i], strstr(inst[i], "/.var/app/") ? "Steam (Flatpak)" : "Steam", 0);
    for (int i = 0; i < ni; i++) {
        char vdf[SU_PATH + 40];
        snprintf(vdf, sizeof vdf, "%s/steamapps/libraryfolders.vdf", inst[i]);
        FILE *f = fopen(vdf, "r");
        if (!f) { snprintf(vdf, sizeof vdf, "%s/config/libraryfolders.vdf", inst[i]); f = fopen(vdf, "r"); }
        char line[1100];
        while (f && fgets(line, sizeof line, f)) {
            char *k = strstr(line, "\"path\"");
            if (!k) continue;
            char *a = strchr(k + 6, '"'), *b;
            if (!a || !(b = strchr(a + 1, '"'))) continue;
            *b = 0;
            char lib[SU_PATH];
            size_t w = 0;
            for (char *r = a + 1; *r && w + 1 < sizeof lib; r++) lib[w++] = (r[0] == '\\' && r[1] == '\\') ? *r++ : *r;   // vdf escapes "\\"
            lib[w] = 0;
            n = add_root(out, n, cap, lib, "Steam library", 0);
        }
        if (f) fclose(f);
    }
    return n;
}
// EmuDeck's games folder: <emulationPath>/roms/switch (emulationPath from the emulationPath= line of
// ~/.config/EmuDeck/settings.sh, only read; else ~/Emulation); RetroDECK's ~/retrodeck/roms/switch
static int emu_roots(SuRoot *out, int n, int cap, const char *home) {
    char p[SU_PATH], line[SU_PATH + 64], root[SU_PATH] = "";
    snprintf(p, sizeof p, "%s/.config/EmuDeck/settings.sh", home);
    FILE *f = fopen(p, "r");
    while (f && !root[0] && fgets(line, sizeof line, f)) {
        char *s = line;
        while (*s == ' ' || *s == '\t') s++;
        if (strncmp(s, "emulationPath=", 14)) continue;
        size_t w = 0;
        for (s += 14; *s && *s != '\n' && *s != '#' && w + 1 < sizeof root; s++) {
            if (*s == '"' || *s == '\'') continue;
            if (!strncmp(s, "$HOME", 5) || !strncmp(s, "${HOME}", 7)) {
                w += (size_t)snprintf(root + w, sizeof root - w, "%s", home);
                if (w >= sizeof root) w = sizeof root - 1;
                s += s[1] == '{' ? 6 : 4;
                continue;
            }
            if (*s == '$') { w = 0; break; }
            root[w++] = *s;
        }
        root[w] = 0;
        if (root[0] != '/') root[0] = 0;
    }
    if (f) fclose(f);
    if (root[0]) { snprintf(p, sizeof p, "%.480s/roms/switch", root); n = add_root(out, n, cap, p, "EmuDeck games", 0); }
    snprintf(p, sizeof p, "%s/Emulation/roms/switch", home);
    n = add_root(out, n, cap, p, "EmuDeck games", 0);
    snprintf(p, sizeof p, "%s/retrodeck/roms/switch", home);
    return add_root(out, n, cap, p, "RetroDECK games", 0);
}
int su_roots(const SyshostSetupCfg *cfg, const char *data_dir, SuRoot *out, int cap) {
    int n = 0;
    if (cfg && cfg->roots) for (int i = 0; cfg->roots[i]; i++) n = add_root(out, n, cap, cfg->roots[i], NULL, 0);
    n = add_root(out, n, cap, data_dir, "Port folder", 0);
    const char *roms = getenv("ROMS");
    if (roms && roms[0]) {
        char p[SU_PATH];
        n = add_root(out, n, cap, roms, "Games (ROMS)", 0);
        snprintf(p, sizeof p, "%s/ports", roms);
        n = add_root(out, n, cap, p, "Ports", 0);
        snprintf(p, sizeof p, "%s/switch", roms);
        n = add_root(out, n, cap, p, "Switch", 0);
    }
    const SyshostSetupFacts *o = cfg ? cfg->facts : NULL;
    SuRoot m[SU_MAX_ROOTS];
    int nm = su_mounts(o && o->mountinfo ? o->mountinfo : NULL, o ? o->sys_block : NULL, m, SU_MAX_ROOTS);
    for (int i = 0; i < nm; i++) n = add_root(out, n, cap, m[i].path, m[i].label, m[i].removable);
    // a test with its own mountinfo sees only its own roots (and the home folder it names in facts->home, if any)
    const char *home = o && o->size >= offsetof(SyshostSetupFacts, home) + sizeof o->home && o->home ? o->home : (o && o->mountinfo ? NULL : getenv("HOME"));
    {
        if (home) {
            char p[SU_PATH];
            n = emu_roots(out, n, cap, home);
            n = add_root(out, n, cap, home, "Home", 0);
            snprintf(p, sizeof p, "%s/Downloads", home);
            n = add_root(out, n, cap, p, "Downloads", 0);
            snprintf(p, sizeof p, "%s/Documents", home);
            n = add_root(out, n, cap, p, "Documents", 0);
            n = steam_roots(out, n, cap, home);
        }
    }
    return n;
}

// ---- the browser's folder list
static int packaged(const char *n);
static int ent_cmp(const void *a, const void *b) {
    const SuEntry *x = a, *y = b;
    if (x->file != y->file) return x->file - y->file;   // folders first
    return strcasecmp(x->name, y->name);
}
int su_list_dir(const char *dir, int hidden, SuEntry **out, int *err) {
    *out = NULL;
    *err = 0;
    DIR *d = opendir(dir);
    if (!d) { *err = errno; return -1; }
    int n = 0, cap = 0;
    SuEntry *v = NULL;
    struct dirent *e;
    char p[SU_PATH + 300];
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' && (!hidden || !strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))) continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        int file = !is_dir(p);
        if (file && (!packaged(e->d_name) || !is_file(p))) continue;   // a game file (a plug-in reads it, or the page says why not)
        if (n == cap) { cap = cap ? cap * 2 : 64; SuEntry *nv = realloc(v, sizeof *v * (size_t)cap); if (!nv) break; v = nv; }
        snprintf(v[n].name, sizeof v[n].name, "%s", e->d_name);
        v[n].file = file;
        // the badge: a cheap stat for the first 200 rows (a folder that is a dump itself); a game file is one
        char q[SU_PATH + 320];
        snprintf(q, sizeof q, "%s/exefs/main", p);
        v[n].game = file || (n < 200 && is_file(q));
        n++;
    }
    closedir(d);
    if (n) qsort(v, (size_t)n, sizeof *v, ent_cmp);
    *out = v;
    return n;
}

// ---- validation (design 4.3)
static int packaged(const char *n) {
    const char *dot = strrchr(n, '.');
    if (!dot) return 0;
    static const char *const ext[] = {".xci", ".nsp", ".nca", ".nsz", ".xcz", NULL};
    for (int i = 0; ext[i]; i++) if (!strcasecmp(dot, ext[i])) return 1;
    return 0;
}
// depth-first to depth 4: the first folder with exefs/main (*pkg: a packaged file seen; pkg_path: the first one)
static __thread char *g_pkg_path;   // (find_root's out-parameter for the first packaged file; su_validate sets it, one caller at a time)
static int find_root(const char *dir, int depth, char *out, size_t n, int *pkg, int *eacces) {
    char p[SU_PATH + 300];
    snprintf(p, sizeof p, "%s/exefs/main", dir);
    if (is_file(p)) { snprintf(out, n, "%s", dir); return 1; }
    if (depth >= 4) return 0;
    DIR *d = opendir(dir);
    if (!d) { if (errno == EACCES) *eacces = 1; return 0; }
    struct dirent *e;
    int hit = 0;
    while (!hit && (e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (nxplat_fs_lstat(p, &st) != 0) continue;
        if (S_ISREG(st.st_mode) && packaged(e->d_name)) {
            if (g_pkg_path && !g_pkg_path[0] && !depth) snprintf(g_pkg_path, SU_PATH, "%s", p);   // the first at the top, whatever readdir showed first below
            *pkg = 1;
        }
        if (S_ISDIR(st.st_mode)) hit = find_root(p, depth + 1, out, n, pkg, eacces);
    }
    closedir(d);
    return hit;
}
const char *su_version_name(const SyshostSetupPort *p, const uint8_t bid[8], int *supported) {
    *supported = 0;
    for (uint32_t i = 0; i < p->expect.n_build_ids; i++)
        if (!memcmp(p->expect.build_ids[i], bid, 8)) { *supported = 1; return p->version_names ? p->version_names[i] : NULL; }
    if (p->other) for (const SyshostSetupKnown *k = p->other; k->label; k++) if (!memcmp(k->build_id, bid, 8)) return k->label;
    return NULL;
}
void su_validate(const SyshostSetupPort *p, const char *path, SuValid *v) {
    memset(v, 0, sizeof *v);
    struct stat st;
    if (path && stat(path, &st) == 0 && S_ISREG(st.st_mode)) { su_pkg_validate(p, path, v); return; }   // a game file
    if (!path || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        v->problem = errno == EACCES ? SYSHOST_SETUP_PR_NO_ACCESS : SYSHOST_SETUP_PR_NOT_FOUND;
        return;
    }
    if (access(path, R_OK | X_OK) != 0) { v->problem = SYSHOST_SETUP_PR_NO_ACCESS; return; }
    int pkg = 0, eacces = 0;
    char first_pkg[SU_PATH] = "";
    static __thread int nested;
    g_pkg_path = first_pkg;
    int found = find_root(path, 0, v->root, sizeof v->root, &pkg, &eacces);
    g_pkg_path = NULL;
    if (!found) {
        // a folder holding a game file (no extracted folders): that file, when a plug-in is installed
        if (pkg && first_pkg[0] && !nested && su_pkg_plugins(p->data_dir) > 0) {
            nested = 1;
            su_pkg_validate(p, first_pkg, v);
            nested = 0;
            return;
        }
        v->problem = pkg ? SYSHOST_SETUP_PR_PACKAGED : eacces ? SYSHOST_SETUP_PR_NO_ACCESS : SYSHOST_SETUP_PR_NOT_FOUND;
        return;
    }
    v->rep.size = sizeof v->rep;
    uint32_t pr = syshost_dump_check(v->root, &p->expect, &v->rep);
    if (pr & SYSHOST_DUMP_TITLE) {
        v->problem = SYSHOST_SETUP_PR_WRONG_GAME;
        snprintf(v->detail, sizeof v->detail, "%s", v->rep.title_id);
    } else if (pr & SYSHOST_DUMP_VERSION_BAD) {
        int sup;
        const char *name = su_version_name(p, v->rep.build_id, &sup);
        v->problem = SYSHOST_SETUP_PR_WRONG_VERSION;
        if (name) snprintf(v->detail, sizeof v->detail, "%s", name);
        else for (int i = 0; i < 8; i++) sprintf(v->detail + 2 * i, "%02X", v->rep.build_id[i]);
    } else if (pr & SYSHOST_DUMP_ROMFS_SMALL) {
        v->problem = SYSHOST_SETUP_PR_UPDATE_ONLY;
    } else if (pr) {
        v->problem = SYSHOST_SETUP_PR_INCOMPLETE;
        snprintf(v->detail, sizeof v->detail, "%s", v->rep.missing_part[0] ? v->rep.missing_part :
                 (pr & SYSHOST_DUMP_NO_ROMFS) ? "romfs" : (pr & SYSHOST_DUMP_NO_MAIN) ? "exefs/main" : "exefs");
    }
}

// ---- the auto-scan worker: the roots to depth 4, time-boxed, cancellable
static uint64_t mono_ms(void) { return nxplat_now_ns() / 1000000; }
static void scan_dir(SyshostSetup *s, const char *dir, int depth, uint64_t end) {
    if (atomic_load(&s->scan_stop) || mono_ms() > end) return;
    char p[SU_PATH + 300];
    snprintf(p, sizeof p, "%s/exefs/main", dir);
    if (is_file(p)) {
        SyshostDumpExpect e = s->port->expect;
        e.measure_dir = 0;
        SyshostDumpReport r = {.size = sizeof r};
        uint32_t pr = syshost_dump_check(dir, &e, &r);
        if (!(pr & (SYSHOST_DUMP_TITLE | SYSHOST_DUMP_NO_MAIN))) {
            pthread_mutex_lock(&s->scan_mu);
            int dup = 0;
            for (int i = 0; i < s->n_hits; i++) if (!strcmp(s->hits[i], dir)) dup = 1;
            if (!dup && s->n_hits < SU_MAX_HITS) { snprintf(s->hits[s->n_hits], SU_PATH, "%s", dir); memcpy(s->hit_bid[s->n_hits], r.build_id, 8); s->n_hits++; }
            pthread_mutex_unlock(&s->scan_mu);
        }
        return;
    }
    if (depth >= 4) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (nxplat_fs_lstat(p, &st) != 0) continue;
        // a game file near a root (depth 2), when a plug-in is installed: the plug-in says whose it is (no writes)
        if (S_ISREG(st.st_mode) && s->scan_pkg && depth <= 2 && st.st_size >= (1 << 20) && !atomic_load(&s->scan_stop) &&
            mono_ms() <= end) {
            SuValid v;
            su_pkg_peek(s->port, p, &v);
            if (!v.problem || v.problem == SYSHOST_SETUP_PR_WRONG_VERSION) {
                pthread_mutex_lock(&s->scan_mu);
                int dup = 0;
                for (int i = 0; i < s->n_hits; i++) if (!strcmp(s->hits[i], p)) dup = 1;
                if (!dup && s->n_hits < SU_MAX_HITS) { snprintf(s->hits[s->n_hits], SU_PATH, "%s", p); memcpy(s->hit_bid[s->n_hits], v.rep.build_id, 8); s->n_hits++; }
                pthread_mutex_unlock(&s->scan_mu);
            }
            continue;
        }
        if (!S_ISDIR(st.st_mode)) continue;
        scan_dir(s, p, depth + 1, end);
    }
    closedir(d);
}
static void *scan_main(void *arg) {
    SyshostSetup *s = arg;
    uint64_t end = mono_ms() + (s->cfg.scan_ms ? s->cfg.scan_ms : 10000);
    for (int i = 0; i < s->n_roots && !atomic_load(&s->scan_stop); i++) scan_dir(s, s->roots[i].path, 0, end);
    atomic_store(&s->scan_done, 1);
    return NULL;
}
void su_scan_start(SyshostSetup *s) {
    su_scan_join(s);
    s->n_hits = 0;
    atomic_store(&s->scan_done, 0);
    atomic_store(&s->scan_stop, 0);
    s->n_roots = su_roots(&s->cfg, s->port->data_dir, s->roots, SU_MAX_ROOTS);
    s->scan_pkg = su_pkg_plugins(s->port->data_dir) > 0;
    if (pthread_create(&s->scan_th, NULL, scan_main, s) == 0) s->scan_started = 1;
    else atomic_store(&s->scan_done, 1);
}
void su_scan_join(SyshostSetup *s) {
    if (!s->scan_started) return;
    atomic_store(&s->scan_stop, 1);
    pthread_join(s->scan_th, NULL);
    s->scan_started = 0;
}
