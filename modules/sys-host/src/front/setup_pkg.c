// sys-host setup engine: a game FILE picked or found (nsp-import, owner 12-03 I). The core never reads the file:
// an installed game-data plug-in does (include/nxglue_gamedata.h). Setup asks the plug-ins whose file it is
// (probe), pairs update files of the same game from beside it (the same folder, its updates/, the parent's updates/),
// takes the plug-in's variants (ABI 1.1) and picks the newest whose build id the port accepts, then writes the game
// folder <data dir>/gamefile/ (gamedata.src naming the plug-in, the files and the variant's options; exefs/ from the
// plug-in's code files) and checks that folder like any dump. Reading in place is the default; the copy-as-folders
// choice (review page) copies the RomFS once through the same source (su_pkg_copy, the build worker's first step).
// No package format, key or file-name knowledge here.
// SPDX-License-Identifier: MIT
#if !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1
#endif
#include "nxplat_proc.h"     // (shared/plat)
#include "nxplat_fs.h"
#include "setup_int.h"
#include "gamedata_int.h"
#include "syshost_gamedata.h"
#include "nxglue_gamedata.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PKG_MAX_PLUGINS 8
#define PKG_MAX_UPDATES 8
#define PKG_MAX_VARIANTS 16

static int is_file(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISREG(st.st_mode); }
static int is_dir(const char *p) { struct stat st; return stat(p, &st) == 0 && S_ISDIR(st.st_mode); }

void su_pkg_dir(const SyshostSetupPort *p, char *out, size_t n) { snprintf(out, n, "%s/gamefile", p->data_dir); }

int su_pkg_plugins(const char *data_dir) {
    char root[SU_PATH], names[PKG_MAX_PLUGINS][33], paths[PKG_MAX_PLUGINS][2400];
    snprintf(root, sizeof root, "%s/gamefile", data_dir ? data_dir : "");
    return syshost_gdplug_list(root, names, paths, PKG_MAX_PLUGINS);
}

// The first installed plug-in that reads file: 1 (*g loaded, pr filled), 0 none, -1 one does but can't use it (why).
// *loaded: how many installed plug-ins loaded.
static int which_plugin(const char *root, const char *file, SyshostGdPlug **g, SyshostGdProbe *pr, char *why, size_t wn,
                        int *loaded) {
    char names[PKG_MAX_PLUGINS][33], paths[PKG_MAX_PLUGINS][2400], w[400];
    int n = syshost_gdplug_list(root, names, paths, PKG_MAX_PLUGINS), refused = 0;
    *g = NULL, *loaded = 0;
    for (int i = 0; i < n; i++) {
        SyshostGdPlug *x = syshost_gdplug_load(paths[i], w, sizeof w);
        if (!x) { fprintf(stderr, "setup: %s\n", w); continue; }
        ++*loaded;
        int k = syshost_gdplug_probe(x, root, file, pr, w, sizeof w);
        if (k > 0) { *g = x; return 1; }
        if (k < 0 && !refused) { refused = 1; snprintf(why, wn, "%s", w); }
        syshost_gdplug_free(x);
    }
    return refused ? -1 : 0;
}

static int same_game(uint64_t a, uint64_t b) { return (a & ~0xFFFull) == (b & ~0xFFFull); }

// update files of the same game: beside the file, in <its folder>/updates, in <its folder>/../updates
static int find_updates(SyshostGdPlug *g, const char *root, const char *file, uint64_t tid, char out[][SU_PATH], int cap) {
    char dir[SU_PATH], dirs[3][SU_PATH];
    snprintf(dir, sizeof dir, "%s", file);
    char *sl = strrchr(dir, '/');
    if (sl) *sl = 0;
    else snprintf(dir, sizeof dir, ".");
    snprintf(dirs[0], SU_PATH, "%s", dir);
    snprintf(dirs[1], SU_PATH, "%.500s/updates", dir);
    snprintf(dirs[2], SU_PATH, "%.480s/../updates", dir);
    int n = 0;
    char real[3][SU_PATH];
    for (int d = 0; d < 3 && n < cap; d++) {
        if (!nxplat_fs_realpath(dirs[d], real[d], SU_PATH)) real[d][0] = 0;
        if (!real[d][0] || (d && !strcmp(real[d], real[0])) || (d == 2 && !strcmp(real[2], real[1]))) continue;
        DIR *dp = opendir(real[d]);
        for (struct dirent *e; dp && n < cap && (e = readdir(dp));) {
            if (e->d_name[0] == '.') continue;
            char p[SU_PATH + 300];
            snprintf(p, sizeof p, "%s/%s", real[d], e->d_name);
            if (!is_file(p) || strlen(p) >= SU_PATH) continue;
            char rf[SU_PATH];
            int self = nxplat_fs_realpath(file, rf, sizeof rf) && !strcmp(rf, p);
            if (self) continue;
            SyshostGdProbe pr;
            char w[300];
            if (syshost_gdplug_probe(g, root, p, &pr, w, sizeof w) == 1 && pr.kind == NXGD_KIND_UPDATE && same_game(pr.title_id, tid))
                snprintf(out[n++], SU_PATH, "%s", p);
        }
        if (dp) closedir(dp);
    }
    return n;
}

static int bid_ok(const SyshostSetupPort *p, const uint8_t bid[32]) {
    if (!p->expect.n_build_ids) return 1;
    int sup;
    su_version_name(p, bid, &sup);
    return sup;
}

// gamedata.src for the choice (rewritten only when it differs: the re-check every 5 s on a problem page)
static int write_src(const char *dir, const char *plugin, const char *file, const char *update, const SyshostGdVariant *v) {
    char text[8192], path[SU_PATH + 40], cur[8192];
    int k = snprintf(text, sizeof text,
                     "; written by setup from the game file you chose; no keys in here (the plug-in reads them)\n"
                     "source = plugin:%s\nbase = %s\n%s%s%s[options]\n", plugin, file, update ? "update = " : "",
                     update ? update : "", update ? "\n" : "");
    for (int i = 0; v && i < v->n_options && k > 0 && (size_t)k < sizeof text; i++) {
        const char *eq = strchr(v->options[i], '=');
        k += snprintf(text + k, sizeof text - (size_t)k, "%.*s = %s\n", (int)(eq - v->options[i]), v->options[i], eq + 1);
    }
    if (k <= 0 || (size_t)k >= sizeof text) return -1;
    snprintf(path, sizeof path, "%s/gamedata.src", dir);
    FILE *f = fopen(path, "r");
    if (f) {
        size_t n = fread(cur, 1, sizeof cur - 1, f);
        fclose(f);
        cur[n] = 0;
        if (!strcmp(cur, text)) return 0;
    }
    char tmp[SU_PATH + 60];
    snprintf(tmp, sizeof tmp, "%s.tmp%ld", path, (long)nxplat_pid());
    f = fopen(tmp, "w");
    if (!f) return -1;
    int ok = fputs(text, f) >= 0;
    ok = fclose(f) == 0 && ok;
    if (!ok || nxplat_fs_rename_replace(tmp, path)) { remove(tmp); return -1; }
    return 1;
}

// write 0: look only (the scan): no folder made; v->rep.build_id = the chosen variant's, v->root = the file
static void pkg_choose(const SyshostSetupPort *p, const char *file, SuValid *v, int write) {
    memset(v, 0, sizeof *v);
    snprintf(v->file, sizeof v->file, "%s", file);
    char dir[SU_PATH], why[600] = "";
    su_pkg_dir(p, dir, sizeof dir);
    SyshostGdPlug *g = NULL;
    SyshostGdProbe pr;
    int loaded;
    int k = which_plugin(dir, file, &g, &pr, why, sizeof why, &loaded);
    if (k == 0) {   // no plug-in reads it: the old answer (extract it first) for a package-looking name, else not a game
        const char *dot = strrchr(file, '.');
        static const char *const ext[] = {".xci", ".nsp", ".nca", ".nsz", ".xcz", NULL};
        v->problem = SYSHOST_SETUP_PR_NOT_FOUND;
        for (int i = 0; dot && ext[i]; i++)
            if (!strcasecmp(dot, ext[i])) v->problem = SYSHOST_SETUP_PR_PACKAGED;
        if (v->problem == SYSHOST_SETUP_PR_PACKAGED && loaded)   // (a plug-in is installed, e.g. the one in the app: never "install it")
            snprintf(v->hint, sizeof v->hint, "No game-file plug-in here reads it: it may be damaged, compressed (not supported yet) or not a "
                                              "game. Dump it again, or extract it with your own tools and keys and choose the folder.");
        return;
    }
    if (k < 0) {
        v->problem = pr.need_option[0] ? SYSHOST_SETUP_PR_KEYS : SYSHOST_SETUP_PR_PACKAGED;
        snprintf(v->detail, sizeof v->detail, "%s", pr.need_label);
        snprintf(v->hint, sizeof v->hint, "%s", why);
        return;
    }
    if (pr.kind == NXGD_KIND_UPDATE) { v->problem = SYSHOST_SETUP_PR_UPDATE_ONLY; goto out; }
    if (p->expect.title_id && pr.title_id && strtoull(p->expect.title_id, NULL, 16) != pr.title_id &&
        !same_game(strtoull(p->expect.title_id, NULL, 16), pr.title_id)) {
        v->problem = SYSHOST_SETUP_PR_WRONG_GAME;
        snprintf(v->detail, sizeof v->detail, "%016llX", (unsigned long long)pr.title_id);
        goto out;
    }
    char ups[PKG_MAX_UPDATES][SU_PATH];
    const char *upv[PKG_MAX_UPDATES + 1];
    int nu = find_updates(g, dir, file, pr.title_id, ups, PKG_MAX_UPDATES);
    for (int i = 0; i < nu; i++) upv[i] = ups[i];
    upv[nu] = NULL;
    SyshostGdVariant var[PKG_MAX_VARIANTS];
    int nv = syshost_gdplug_variants(g, dir, file, upv, var, PKG_MAX_VARIANTS, why, sizeof why);
    const SyshostGdVariant *pick = NULL;
    if (nv == -1) {
        v->problem = SYSHOST_SETUP_PR_PACKAGED;
        snprintf(v->hint, sizeof v->hint, "%s", why);
        goto out;
    }
    for (int i = 0; i < nv && !pick; i++)
        if (var[i].has_build_id && bid_ok(p, var[i].build_id)) pick = &var[i];
    if (nv > 0 && !pick) {   // no variant the port plays: name the newest found and what is needed
        int sup;
        const char *name = su_version_name(p, var[0].build_id, &sup);
        v->problem = SYSHOST_SETUP_PR_WRONG_VERSION;
        if (name) snprintf(v->detail, sizeof v->detail, "%s", name);
        else if (var[0].display_version[0]) snprintf(v->detail, sizeof v->detail, "%s", var[0].display_version);
        else for (int i = 0; i < 8; i++) sprintf(v->detail + 2 * i, "%02X", var[0].build_id[i]);
        snprintf(v->hint, sizeof v->hint, "%s%s", nu ? "Your update files hold other versions. " : "",
                 "Put the update file of the version this needs beside the game file or in its updates folder.");
        goto out;
    }
    // nv == -2 (an ABI 1.0 plug-in): the file as it opens, no update pairing
    const char *upd = pick && pick->update >= 0 ? ups[pick->update] : NULL;
    if (!write) {
        snprintf(v->root, sizeof v->root, "%s", file);
        if (pick) memcpy(v->rep.build_id, pick->build_id, 8);
        if (upd) snprintf(v->hint, sizeof v->hint, "with the update %.200s", upd);
        goto out;
    }
    su_mkdirs(dir);
    if (write_src(dir, syshost_gdplug_name(g), file, upd, pick) < 0) {
        v->problem = SYSHOST_SETUP_PR_NO_ACCESS;
        snprintf(v->hint, sizeof v->hint, "can't write %.200s/gamedata.src", dir);
        goto out;
    }
    syshost_gdplug_free(g), g = NULL;
    if (syshost_gamedata_exefs(dir, NULL, why, sizeof why) < 0) {
        v->problem = SYSHOST_SETUP_PR_PACKAGED;
        snprintf(v->hint, sizeof v->hint, "%s", why);
        return;
    }
    SuValid w;
    su_validate(p, dir, &w);   // the folder now: exefs/ written, the RomFS through the plug-in
    char keep_file[SU_PATH];
    snprintf(keep_file, sizeof keep_file, "%s", file);
    *v = w;
    snprintf(v->file, sizeof v->file, "%s", keep_file);
    if (upd) snprintf(v->hint, sizeof v->hint, "with the update %.200s", upd);
    return;
out:
    syshost_gdplug_free(g);
}

void su_pkg_validate(const SyshostSetupPort *p, const char *file, SuValid *v) { pkg_choose(p, file, v, 1); }
void su_pkg_peek(const SyshostSetupPort *p, const char *file, SuValid *v) { pkg_choose(p, file, v, 0); }

// The device has AES instructions (a device fact): reading in place costs little CPU; without them, copying once is
// the better default (owner 12-03 I).
int su_pkg_hw_aes(void) {
    FILE *f = fopen("/proc/cpuinfo", "r");
    if (!f) return 1;
    char line[4096];
    int aes = 0;
    while (!aes && fgets(line, sizeof line, f)) {
        if (strncmp(line, "flags", 5) && strncmp(line, "Features", 8)) continue;
        for (char *sp = NULL, *t = strtok_r(strchr(line, ':') ? strchr(line, ':') + 1 : line, " \t\n", &sp); t && !aes; t = strtok_r(NULL, " \t\n", &sp))
            aes = !strcmp(t, "aes");
    }
    fclose(f);
    return aes;
}

int su_pkg_is_file_install(const char *dump) {
    char p[SU_PATH + 40], line[512];
    snprintf(p, sizeof p, "%s/gamedata.src", dump);
    FILE *f = fopen(p, "r");
    int yes = 0;
    while (f && !yes && fgets(line, sizeof line, f)) yes = !strncmp(line, "source = plugin:", 16) || !strncmp(line, "source=plugin:", 14);
    if (f) fclose(f);
    return yes;
}

// Copy as folders: every RomFS file through the source the run would use into <dump>/romfs (via romfs.part), then
// gamedata.src is set aside (gamedata.src.copied) so the folder serves the game. exefs/ is already there.
int su_pkg_copy(const char *dump, void (*progress)(void *, uint64_t, uint64_t), int (*cancelled)(void *), void *ctx, char *why,
                size_t wn) {
    char w[600] = "";
    SyshostRomfs *r = syshost_gamedata_open_root(dump, NULL, 0, w, sizeof w);
    if (!r) { snprintf(why, wn, "can't open the game file: %s", w); return -1; }
    uint32_t n = syshost_romfs_file_count(r);
    uint64_t total = 0, done = 0;
    for (uint32_t i = 0; i < n; i++) {
        SyshostRomfsFile fi;
        if (!syshost_romfs_file(r, i, &fi)) total += fi.size;
    }
    char part[SU_PATH + 20], fin[SU_PATH + 20], p[SU_PATH + 1100];
    snprintf(part, sizeof part, "%s/romfs.part", dump);
    snprintf(fin, sizeof fin, "%s/romfs", dump);
    if (is_dir(fin)) { syshost_romfs_close(r); snprintf(why, wn, "%.200s already exists", fin); return -1; }
    su_mkdirs(part);
    size_t cap = 4u << 20;
    uint8_t *buf = malloc(cap);
    int rc = buf ? 0 : -1;
    if (!buf) snprintf(why, wn, "out of memory");
    for (uint32_t i = 0; i < n && !rc; i++) {
        SyshostRomfsFile fi;
        if (syshost_romfs_file(r, i, &fi) || !fi.path || strstr(fi.path, "..")) continue;
        snprintf(p, sizeof p, "%s/%s", part, fi.path);
        char *sl = strrchr(p, '/');
        if (sl) { *sl = 0; su_mkdirs(p); *sl = '/'; }
        FILE *f = fopen(p, "wb");
        if (!f) { snprintf(why, wn, "can't write %.200s (%s)", p, strerror(errno)); rc = -1; break; }
        for (uint64_t o = 0; o < fi.size && !rc;) {
            uint64_t k = fi.size - o < cap ? fi.size - o : cap;
            if (syshost_romfs_read(r, buf, k, fi.start + o) != (int64_t)k) { snprintf(why, wn, "read error in %.200s", fi.path); rc = -1; }
            else if (fwrite(buf, 1, (size_t)k, f) != k) { snprintf(why, wn, "write error (disk full?) at %.200s", p); rc = -1; }
            o += k, done += k;
            if (progress) progress(ctx, done, total);
            if (cancelled && cancelled(ctx)) { snprintf(why, wn, "cancelled"); rc = -2; }
        }
        if (fclose(f) && !rc) { snprintf(why, wn, "write error (disk full?) at %.200s", p); rc = -1; }
    }
    free(buf);
    syshost_romfs_close(r);
    if (rc) return rc;   // romfs.part stays for a look; the next copy starts over (rename below never happened)
    char src[SU_PATH + 40], aside[SU_PATH + 40];
    snprintf(src, sizeof src, "%s/gamedata.src", dump);
    snprintf(aside, sizeof aside, "%s/gamedata.src.copied", dump);
    if (rename(part, fin) || rename(src, aside)) { snprintf(why, wn, "can't finish the copy in %.200s (%s)", dump, strerror(errno)); return -1; }
    return 0;
}
