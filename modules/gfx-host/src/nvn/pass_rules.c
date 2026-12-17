// Named post-pass rules (include/gfxhost_passes.h): a port's small hand-written table of
// the post passes a player may turn off (bloom, tilt-shift blur, ...), each matched (1) by the game's own shader-program
// name where the player's game files carry one, else (2) by a structural signature of the draw, resolved to fragment-
// shader hashes on the player's machine and cached in the run folder (cache/pass_rules.map, never shipped). The
// action is exec.c's pass skip (drop the draw, or copy its input into its target).
//
// Rules file (GFXHOST_PASS_RULES=<path>, a port's own file in its repository): one rule per line, tab-separated
//   label <TAB> menu text <TAB> match <TAB> drop|copy|up|up:noaa|ao|upin|upin:noaa|auto|zero|one <TAB> on|off [<TAB> class[,info]]
// class (r84, optional): one of the standard effect classes (pass_classes.c: bloom, dof, vignette, ...); the rule then
// has no row of its own: the "Effects" master and the class's row decide (include/gfxhost_passes.h). ",info":
// the effect carries gameplay information (a low-health vignette, a damage flash): master Off leaves it to its class
// row. auto (r84): drop the draw when it blends onto its target (it adds on top), else copy its input on (a later
// pass reads its output); decided at the first draw of each fragment shader. zero / one (r84): instead of the draw,
// its colour target gets 0 (a source a later pass adds: a bloom bright pass, a lens-flare or god-ray mask) or 1 (a
// factor a later pass multiplies by: ambient occlusion), so the combined pass that reads it draws as if the effect
// were absent.
// up (scene / UI split S3): the draw is not made; its input reaches its colour target through the library's upscaler in
// one step (exec_copy.c pass_skip_up: temporal upscaler, else AA at the input's size + FSR 1, else a linear blit).
// up:noaa: the same without our AA (the matched draw is a plain resample and the game anti-aliases its scene itself, or
// draws none: FSR 1 alone, else a linear blit).
// ao (generic ambient occlusion, research/generic-ao-20261201.md): an ADDED effect, so it acts while its row is ON (the
// other actions act while theirs is off); give it "off" (never a default). Before the matched draw (the scene.s first draw
// after its opaque geometry), once per frame, the draw.s colour target 0 is multiplied by an AO term from its depth target
// (exec_ao.c: XeGTAO, half size); the draw is then made as usual. Camera values: the profile value GFXHOST_AO.
// upin (split L3): the draw IS made, but its largest input smaller than its target (the scene, in a composite that
// also mixes bloom or a grade) is first upscaled to the target's size in its own format (HDR stays HDR: exec_copy.c
// pass_upin) and the draw samples that image. upin:noaa: no AA of ours before the upscale.
// class,native (r88): the rule is the library's replacement for the class's game pass (actions up, up:noaa, upin,
// upin:noaa, ao only) and acts while its class is Native; its class row becomes a CHOICE (Off / Game / Native, the values
// the class's rules make possible: include/gfxhost_passes.h). Its on|off column gives the class default: on = Game,
// off = Native. While a class is Native its removing rules act too (the game's pass is replaced, not doubled).
// label: [a-z0-9_] (the NXGLUE_DEBUG_TUNE=pass_effects key; at most 23); menu text: our own short description, never the game's
// name verbatim (at most 26 shown); on = the effect is drawn by default (the game's look). Lines with the same label
// make one row (several programs for one effect). '#' starts a comment line. Matches:
//   name:<glob>          a shader program (shading model) in the game's *.bfsha archives: "<model>" or
//                        "<archive>/<model>" (archive = file name without .bfsha); '*' and '?' globs. Every fragment
//                        stage of every variation of the program is mapped. AGL games (ShaderData/<archive>.szs: Yaz0,
//                        SARC, a compiled .sharcb; agl_archive.c): "<program>" or "<archive>/<program>", optionally
//                        "[MACRO=v,...]" after it: only the variations with those macro values (first listed macro =
//                        the most significant digit of the combination number).
//                        A .bfsha inside an .szs is read as a plain one (archive = its name without .bfsha).
//   sig:<k[=v]>,...      the first draw a fragment shader is seen in: rt=full|half|quarter|1/<n>|<w>x<h> (colour
//                        target 0 against the largest colour target so far), fmt=0x<nvn format>, tex=<n> or tex>=<n>
//                        (fragment textures), full (the viewport covers the target), tri (3 vertices), quad (4 or 6),
//                        blend=off|add|alpha, present (the target is presented), t0..t3=<ratio> (fragment texture
//                        i against the largest colour target, as rt=). All keys must hold.
//   vfx:<glob>           (r90) every fragment shader of the game's particle effect archives (VFXB: *.ptcl files, and
//                        VFXB members of an .szs): the effect system's own shaders (sparks, dust, smoke, snow), for
//                        the draw classes particles / weather. The glob is the effect file's name without extension
//                        ("*", "Bg", "Enemy*"); with a '/', "<szs>/<member>" for members of an .szs ("AllEffectData/*").
//                        Several vfx rules: the first rule whose glob matches a file takes its shaders; a shader in
//                        several files keeps the earliest rule of the table, and a name rule wins over any vfx rule
//                        (put a specific weather rule before a "vfx:*" particles rule). A glob without '/' opens
//                        every .szs once (first run; cached).
//   hash:<16 hex>        one fragment shader (a player's local file only: hashes are derived from the game, never
//                        committed; the NXGLUE_DEBUG_TEST=pass_skip_file hash list does the same without a row)
// SPDX-License-Identifier: MIT
#include "pass_rules.h"

#include <dirent.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "agl_archive.h"
#include "host.h"
#include "gfxhost_passes.h"

enum { M_NAME = 1, M_SIG = 2, M_HASH = 3, M_VFX = 4, MAX_RULES = 64, MAX_ROWS = 24 };
typedef struct {
    uint8_t rt_kind;             // 0 any, 1 ratio (rt_den), 2 exact size
    uint32_t rt_den, rt_w, rt_h, fmt;
    uint32_t tden[4];            // t<i>=<ratio>: fragment texture i against the largest colour target (0: any)
    int tex, tex_min;            // -1: any
    int8_t blend;                // -1 any
    bool full, tri, quad, present;
} Sig;
typedef struct { int row, kind, act; bool info, native; char pat[96]; uint64_t hash; Sig sig; } Rule;
typedef struct { char label[24], text[40]; int def, cls; _Atomic int on; } PRow;   // (cls: -1 none, else the class)

// the effect classes (r84): the master and, per class, its default (on when any of its labels is on by default), its
// Custom value, whether a rule of it carries information. r88: the values are GFXHOST_PASS_CLASS_VALUE_OFF / _GAME (= the
// r84 on) / _NATIVE; cls_rm: a class rule removes the game's pass, cls_nat: a native rule, cls_game: a rule matches the
// game's own pass (any but a native ao)
static _Atomic int fx_master;
static _Atomic int cls_on[GFXHOST_PASS_CLASS_COUNT];
static int cls_def[GFXHOST_PASS_CLASS_COUNT];
static uint32_t cls_mask, cls_info, cls_rm, cls_nat, cls_game;
enum { CV_OFF = GFXHOST_PASS_CLASS_VALUE_OFF, CV_GAME = GFXHOST_PASS_CLASS_VALUE_GAME, CV_NATIVE = GFXHOST_PASS_CLASS_VALUE_NATIVE };
static bool cls_has(int c, int v) {   // the class offers value v (r88)
    uint32_t b = 1u << c;
    if (v == CV_NATIVE) return cls_nat & b;
    if (v == CV_GAME) return cls_game & b;
    return v == CV_OFF && ((cls_rm & b) || !(cls_game & b));
}
static int cls_norm(int c, int v) {   // a value the class offers (a saved native on a port without one: Game, ...)
    if (cls_has(c, v)) return v;
    if (v == CV_NATIVE) return cls_has(c, CV_GAME) ? CV_GAME : CV_OFF;
    return v == CV_GAME ? CV_OFF : cls_has(c, CV_GAME) ? CV_GAME : CV_NATIVE;
}
enum { ROW_MASTER = 0x100, ROW_CLASS = 0x200 };   // row ids past the label rows

static Rule rules[MAX_RULES];
static int nrules;
static PRow rows[MAX_ROWS];
static int nrows;
static uint64_t rules_fnv = 0xcbf29ce484222325ull;
static _Atomic uint32_t gen;
static int ready;                // 0 not loaded, 1 rules read, 2 resolved
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int sig_rules;            // signature rules not resolved yet (any)

// resolved map: hash -> rule index + 1; how it was found (1 name, 2 signature, 3 hash)
typedef struct { uint64_t h; uint16_t rule; uint8_t how; } Ent;
static Ent *map;
static size_t map_cap, map_n;
static uint64_t *checked;        // hashes a signature was tried on (this run)
static size_t chk_cap, chk_n;
static bool map_dirty;
static char *port_rules;         // (gfxhost_pass_set_rules)

static uint64_t fnv(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = p;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}

static void map_put(uint64_t h, int rule, int how) {
    if (!h) return;
    if ((map_n + 1) * 2 > map_cap) {
        size_t cap = map_cap ? map_cap * 2 : 1024;
        Ent *t = calloc(cap, sizeof *t);
        if (!t) return;
        for (size_t i = 0; i < map_cap; i++)
            if (map[i].h) {
                size_t j = map[i].h & (cap - 1);
                while (t[j].h) j = (j + 1) & (cap - 1);
                t[j] = map[i];
            }
        free(map);
        map = t, map_cap = cap;
    }
    size_t j = h & (map_cap - 1);
    while (map[j].h && map[j].h != h) j = (j + 1) & (map_cap - 1);
    if (!map[j].h) map_n++;
    else if (map[j].how == 1 && how != 1) return;   // (a name match is never overridden by a signature or a vfx rule)
    else if (map[j].how == 4 && (how == 2 || (how == 4 && rule + 1 >= map[j].rule))) return;   // (a vfx match: not by a
    // signature; between vfx rules the earlier rule in the table wins, whatever order the files are scanned in)
    map[j] = (Ent){h, (uint16_t)(rule + 1), (uint8_t)how};
}
static const Ent *map_get(uint64_t h) {
    if (!map_cap || !h) return NULL;
    for (size_t j = h & (map_cap - 1); map[j].h; j = (j + 1) & (map_cap - 1))
        if (map[j].h == h) return &map[j];
    return NULL;
}
static bool chk_add(uint64_t h) {  // false: tried before
    if ((chk_n + 1) * 2 > chk_cap) {
        size_t cap = chk_cap ? chk_cap * 2 : 1024;
        uint64_t *t = calloc(cap, sizeof *t);
        if (!t) return false;
        for (size_t i = 0; i < chk_cap; i++)
            if (checked[i]) {
                size_t j = checked[i] & (cap - 1);
                while (t[j]) j = (j + 1) & (cap - 1);
                t[j] = checked[i];
            }
        free(checked);
        checked = t, chk_cap = cap;
    }
    size_t j = h & (chk_cap - 1);
    while (checked[j]) { if (checked[j] == h) return false; j = (j + 1) & (chk_cap - 1); }
    checked[j] = h, chk_n++;
    return true;
}

static void agl_scan_end(void);
void gfxhost__pr_reset(void) {
    agl_scan_end();
    nrules = nrows = 0, sig_rules = 0, ready = 0;
    rules_fnv = 0xcbf29ce484222325ull;
    free(map), map = NULL, map_cap = map_n = 0;
    free(checked), checked = NULL, chk_cap = chk_n = 0;
    map_dirty = false;
    free(port_rules), port_rules = NULL;
    atomic_store(&fx_master, GFXHOST_PASS_FX_GAME);
    cls_mask = cls_info = cls_rm = cls_nat = cls_game = 0;
    for (int c = 0; c < GFXHOST_PASS_CLASS_COUNT; c++) cls_def[c] = 0, atomic_store(&cls_on[c], 0);
    atomic_fetch_add(&gen, 1);
}
int gfxhost__pr_mapped(void) { return (int)map_n; }
void gfxhost__pr_set_ready(void) { ready = 2; }

bool gfxhost__pr_glob(const char *p, const char *s) {
    const char *star = NULL, *ss = NULL;
    while (*s) {
        if (*p == '*') { star = p++, ss = s; continue; }
        if (*p == '?' || *p == *s) { p++, s++; continue; }
        if (star) { p = star + 1, s = ++ss; continue; }
        return false;
    }
    while (*p == '*') p++;
    return !*p;
}

// ---- the rules file
static bool parse_sig(const char *s, Sig *g) {
    memset(g, 0, sizeof *g);
    g->tex = g->tex_min = -1, g->blend = -1;
    char buf[160];
    snprintf(buf, sizeof buf, "%s", s);
    for (char *save = NULL, *k = strtok_r(buf, ",", &save); k; k = strtok_r(NULL, ",", &save)) {
        if (!strcmp(k, "full")) g->full = true;
        else if (!strcmp(k, "tri")) g->tri = true;
        else if (!strcmp(k, "quad")) g->quad = true;
        else if (!strcmp(k, "present")) g->present = true;
        else if (!strncmp(k, "rt=", 3)) {
            const char *v = k + 3;
            unsigned w, h, d;
            if (!strcmp(v, "full")) g->rt_kind = 1, g->rt_den = 1;
            else if (!strcmp(v, "half")) g->rt_kind = 1, g->rt_den = 2;
            else if (!strcmp(v, "quarter")) g->rt_kind = 1, g->rt_den = 4;
            else if (sscanf(v, "1/%u", &d) == 1 && d) g->rt_kind = 1, g->rt_den = d;
            else if (sscanf(v, "%ux%u", &w, &h) == 2) g->rt_kind = 2, g->rt_w = w, g->rt_h = h;
            else return false;
        } else if (k[0] == 't' && k[1] >= '0' && k[1] <= '3' && k[2] == '=') {
            const char *v = k + 3;
            unsigned d;
            uint32_t *t = &g->tden[k[1] - '0'];
            if (!strcmp(v, "full")) *t = 1;
            else if (!strcmp(v, "half")) *t = 2;
            else if (!strcmp(v, "quarter")) *t = 4;
            else if (sscanf(v, "1/%u", &d) == 1 && d) *t = d;
            else return false;
        } else if (!strncmp(k, "fmt=", 4)) g->fmt = (uint32_t)strtoul(k + 4, NULL, 0);
        else if (!strncmp(k, "tex>=", 5)) g->tex_min = atoi(k + 5);
        else if (!strncmp(k, "tex=", 4)) g->tex = atoi(k + 4);
        else if (!strncmp(k, "blend=", 6)) {
            const char *v = k + 6;
            g->blend = !strcmp(v, "off") ? 0 : !strcmp(v, "add") ? 1 : !strcmp(v, "alpha") ? 2 : -2;
            if (g->blend == -2) return false;
        } else return false;
    }
    return true;
}
static bool label_ok(const char *s) {
    if (!*s || strlen(s) > 23 || !strcmp(s, "fx") || !strncmp(s, "fx_", 3)) return false;   // (fx, fx_*: the classes' keys)
    for (; *s; s++) if (!((*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '_')) return false;
    return true;
}
int gfxhost__pr_parse(const char *text) {
    rules_fnv = fnv(rules_fnv, text, strlen(text));
    int lineno = 0;
    for (const char *p = text; *p;) {
        const char *e = strchr(p, '\n');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        char line[512];
        snprintf(line, sizeof line, "%.*s", (int)(n < 511 ? n : 511), p);
        p += n + (e ? 1 : 0);
        lineno++;
        size_t l = strlen(line);
        while (l && (line[l - 1] == '\r' || line[l - 1] == ' ')) line[--l] = 0;
        if (!l || line[0] == '#') continue;
        char *f[6] = {0};
        int nf = 0;
        for (char *save = NULL, *t = strtok_r(line, "\t", &save); t && nf < 6; t = strtok_r(NULL, "\t", &save)) f[nf++] = t;
        Rule r = {0};
        bool ok = nf >= 5 && label_ok(f[0]) && nrules < MAX_RULES;
        if (ok) r.act = !strcmp(f[3], "drop") ? PR_DROP : !strcmp(f[3], "copy") ? PR_COPY : !strcmp(f[3], "up") ? PR_UP : !strcmp(f[3], "ao") ? PR_AO
                      : !strcmp(f[3], "upin") ? PR_UPIN : !strcmp(f[3], "upin:noaa") ? PR_UPIN_NOAA
                      : !strcmp(f[3], "up:noaa") ? PR_UP_NOAA : !strcmp(f[3], "auto") ? PR_AUTO : !strcmp(f[3], "zero") ? PR_ZERO : !strcmp(f[3], "one") ? PR_ONE : 0;
        int def = ok ? (!strcmp(f[4], "on") ? 1 : !strcmp(f[4], "off") ? 0 : -1) : -1;
        int cls = -1;
        if (ok && nf == 6) {   // class[,info][,native]
            char *fl = strchr(f[5], ',');
            if (fl) *fl++ = 0;
            cls = gfxhost__pass_class_find(f[5]);
            ok = cls >= 0;
            for (char *save = NULL, *t = fl ? strtok_r(fl, ",", &save) : NULL; ok && t; t = strtok_r(NULL, ",", &save))
                if (!strcmp(t, "info") && !r.info) r.info = true;
                else if (!strcmp(t, "native") && !r.native) r.native = true;
                else ok = false;
            if (r.native)   // (r88: the library's replacements only)
                ok = ok && (r.act == PR_UP || r.act == PR_UP_NOAA || r.act == PR_UPIN || r.act == PR_UPIN_NOAA || r.act == PR_AO);
        }
        ok = ok && r.act && def >= 0;
        if (ok && !strncmp(f[2], "name:", 5) && f[2][5]) r.kind = M_NAME, snprintf(r.pat, sizeof r.pat, "%s", f[2] + 5);
        else if (ok && !strncmp(f[2], "vfx:", 4) && f[2][4]) r.kind = M_VFX, snprintf(r.pat, sizeof r.pat, "%s", f[2] + 4);
        else if (ok && !strncmp(f[2], "sig:", 4)) r.kind = M_SIG, ok = parse_sig(f[2] + 4, &r.sig);
        else if (ok && !strncmp(f[2], "hash:", 5)) r.kind = M_HASH, r.hash = strtoull(f[2] + 5, NULL, 16), ok = r.hash != 0;
        else ok = false;
        if (!ok) { LOG("[vk] pass rules line %d not understood: skipped\n", lineno); continue; }
        int row = -1;
        for (int i = 0; i < nrows; i++) if (!strcmp(rows[i].label, f[0])) row = i;
        if (row < 0) {
            if (nrows >= MAX_ROWS) { LOG("[vk] pass rules line %d: past %d labels, skipped\n", lineno, MAX_ROWS); continue; }
            row = nrows++;
            snprintf(rows[row].label, sizeof rows[row].label, "%s", f[0]);
            snprintf(rows[row].text, sizeof rows[row].text, "%s", f[1]);
            rows[row].def = def;
            rows[row].cls = cls;
            atomic_store(&rows[row].on, def);
        } else if (rows[row].cls != cls) LOG("[vk] pass rules line %d: label %s keeps the class of its first line\n", lineno, f[0]);
        if (rows[row].cls >= 0) {   // (the class default: Game when any of its labels is on, Native when a native rule says off)
            int c = rows[row].cls, v = r.native ? (def ? CV_GAME : CV_NATIVE) : rows[row].def ? CV_GAME : CV_OFF;
            if (!(cls_mask & 1u << c) || v > cls_def[c]) cls_def[c] = v, atomic_store(&cls_on[c], v);
            cls_mask |= 1u << c;
            if (r.native) cls_nat |= 1u << c;
            else if (r.act != PR_AO) cls_rm |= 1u << c;
            if (!(r.native && r.act == PR_AO)) cls_game |= 1u << c;   // (a native ao adds ours where the game has none)
        }
        if (r.info && rows[row].cls >= 0) cls_info |= 1u << rows[row].cls;
        r.row = row;
        if (r.kind == M_SIG) sig_rules++;
        rules[nrules++] = r;
        if (r.kind == M_HASH) map_put(r.hash, nrules - 1, 3);
    }
    return nrules;
}
int gfxhost__pr_effects(const char *s) {
    int set = 0;
    while (s && *s) {
        const char *e = strchr(s, ',');
        size_t n = e ? (size_t)(e - s) : strlen(s);
        char kv[64];
        snprintf(kv, sizeof kv, "%.*s", (int)(n < 63 ? n : 63), s);
        char *eq = strchr(kv, '=');
        if (eq) {
            *eq = 0;
            int v = !strcmp(eq + 1, "on") || !strcmp(eq + 1, "1") ? 1 : !strcmp(eq + 1, "off") || !strcmp(eq + 1, "0") ? 0 : -1;
            if (!strcmp(kv, "fx")) {   // the master: game | custom | off
                int m = !strcmp(eq + 1, "game") ? GFXHOST_PASS_FX_GAME : !strcmp(eq + 1, "custom") ? GFXHOST_PASS_FX_CUSTOM
                      : !strcmp(eq + 1, "off") ? GFXHOST_PASS_FX_OFF : -1;
                if (m >= 0 && cls_mask) atomic_store(&fx_master, m), set++;
            } else if (!strncmp(kv, "fx_", 3)) {   // (r88: on = Game, off = Off, native)
                int c = gfxhost__pass_class_find(kv + 3), cv = !strcmp(eq + 1, "native") ? CV_NATIVE : v;
                if (c >= 0 && cv >= 0 && (cls_mask & 1u << c)) atomic_store(&cls_on[c], cls_norm(c, cv)), set++;
            }
            for (int i = 0; v >= 0 && i < nrows; i++) {
                if (strcmp(rows[i].label, kv)) continue;
                if (rows[i].cls < 0) atomic_store(&rows[i].on, v), set++;
                else if (cls_norm(rows[i].cls, v) != cls_def[rows[i].cls]) {   // (a label saved before its rule had a class: its class, Custom)
                    atomic_store(&cls_on[rows[i].cls], cls_norm(rows[i].cls, v)), set++;
                    if (atomic_load(&fx_master) == GFXHOST_PASS_FX_GAME) atomic_store(&fx_master, GFXHOST_PASS_FX_CUSTOM);
                }
            }
        }
        s += n + (e ? 1 : 0);
    }
    atomic_fetch_add(&gen, 1);
    return set;
}

// ---- name rules: the game's shader archives (*.bfsha). Each archive holds its shader programs as records that point
// at the program's name (a length-prefixed string in the archive's string pool) and at its BNSH shader container (the
// nn::gfx shader file whose variations' stage codes shader_prep.c already indexes). The record is found as the 8-byte
// field that holds the container's offset; its name as the nearest field within 0x80 bytes of it that points at a
// printable length-prefixed string. Observed on the player's files (one port: 57 of 57 containers named, VERIFIED);
// a container without a name is skipped.
static uint32_t rd32(const uint8_t *d, size_t o) { uint32_t v; memcpy(&v, d + o, 4); return v; }
static uint64_t rd64(const uint8_t *d, size_t o) { uint64_t v; memcpy(&v, d + o, 8); return v; }
static bool str_at(const uint8_t *d, size_t n, uint64_t v, char *out, size_t cap) {
    if (v + 3 > n) return false;
    uint32_t l = d[v] | (uint32_t)d[v + 1] << 8;
    if (!l || l >= cap || v + 2 + l >= n || d[v + 2 + l]) return false;
    for (uint32_t i = 0; i < l; i++) if (d[v + 2 + i] <= 32 || d[v + 2 + i] >= 127) return false;
    memcpy(out, d + v + 2, l), out[l] = 0;
    return true;
}
// the fragment stages of one BNSH container at d[b..] (the layout of shader_prep.c idx_bnsh): their full code hashes
// (shader_code_hash over the code up to the end of its constants = exec.c's shader_stage_hash). Not the exec.c window
// hash: that one has another seed and, for code under 0x230 bytes, covers bytes past the shader in guest memory.
static int bnsh_fs(const uint8_t *d, size_t n, size_t b, uint64_t *out, int cap) {
    int k = 0;
    if (b + 0x20 > n || memcmp(d + b + 0xC, "\xff\xfe", 2)) return 0;
    size_t fsz = rd32(d, b + 0x1C), first = (size_t)d[b + 0x16] | (size_t)d[b + 0x17] << 8;
    if (fsz < 0x40 || b + fsz > n || first + 0x28 > fsz || memcmp(d + b + first, "grsc", 4)) return 0;
    size_t c = first + 0x10;
    uint32_t nvar = rd32(d, b + c + 0xC);
    uint64_t pvar = rd64(d, b + c + 0x10);
    if (pvar >= fsz || nvar > (fsz - pvar) / 0x40) return 0;
    for (uint32_t v = 0; v < nvar && k < cap; v++) {
        uint64_t pbin = rd64(d, b + pvar + (uint64_t)v * 0x40 + 0x10);
        if (!pbin || pbin + 0x38 > fsz) continue;
        uint64_t pc = rd64(d, b + pbin + 8 + 8 * 4);            // stage 4: pixel (VS, HS, DS, GS, PS, CS)
        if (!pc || pc + 0x20 > fsz) continue;
        uint64_t pctl = rd64(d, b + pc + 8), pcode = rd64(d, b + pc + 0x10);
        uint32_t csz = rd32(d, b + pc + 0x18);
        if (pctl + 0x750 > fsz || pcode >= fsz || csz > fsz - pcode) continue;
        uint32_t coff = rd32(d, b + pctl + 0x700), cs = rd32(d, b + pctl + 0x6FC);   // (control: constants offset, size)
        if (!coff || coff > csz || cs > csz - coff) continue;
        uint64_t h = fnv(0xcbf29ce484222325ull, d + b + pcode, (size_t)coff + cs);
        bool dup = false;
        for (int i = 0; i < k && !dup; i++) dup = out[i] == h;
        if (!dup) out[k++] = h;
    }
    return k;
}
int gfxhost__pr_scan_buf(const uint8_t *d, size_t n, const char *archive) {
    int any = 0, mapped = 0;
    for (int i = 0; i < nrules; i++) any |= rules[i].kind == M_NAME;
    if (!any || n < 0x40) return 0;
    size_t nb = 0, cb = 64;
    uint64_t *bn = malloc(cb * sizeof *bn), *ref = NULL;
    for (size_t i = 0; bn && i + 8 <= n; i += 8)
        if (!memcmp(d + i, "BNSH\0\0\0\0", 8)) {
            if (nb == cb) { uint64_t *t = realloc(bn, (cb *= 2) * sizeof *bn); if (!t) break; bn = t; }
            bn[nb++] = i;
        }
    if (!nb) { free(bn); return 0; }
    ref = calloc(nb, sizeof *ref);  // (the first field pointing at each container; containers are sorted)
    for (size_t i = 0; ref && i + 8 <= n && i < bn[nb - 1]; i += 8) {
        uint64_t v = rd64(d, i);
        if (v < bn[0] || v > bn[nb - 1] || (v & 7)) continue;
        size_t lo = 0, hi = nb;
        while (lo < hi) { size_t m = (lo + hi) / 2; if (bn[m] < v) lo = m + 1; else hi = m; }
        if (lo < nb && bn[lo] == v && !ref[lo]) ref[lo] = i + 1;
    }
    uint64_t *hs = malloc(4096 * sizeof *hs);
    for (size_t k = 0; ref && hs && k < nb; k++) {
        if (!ref[k]) continue;
        size_t r = ref[k] - 1;
        char name[128] = "", s[128];
        int best = 1 << 30;
        for (int off = -0x80; off < 0x80; off += 8) {
            if ((int64_t)r + off < 0 || r + off + 8 > n) continue;
            int a = off < 0 ? -off : off;
            if (a < best && str_at(d, n, rd64(d, r + off), s, sizeof s)) best = a, strcpy(name, s);
        }
        if (!*name) continue;
        char full[256];
        snprintf(full, sizeof full, "%s/%s", archive ? archive : "", name);
        for (int i = 0; i < nrules; i++) {
            if (rules[i].kind != M_NAME) continue;
            if (!gfxhost__pr_glob(rules[i].pat, strchr(rules[i].pat, '/') ? full : name)) continue;
            int m = bnsh_fs(d, n, bn[k], hs, 4096);
            for (int j = 0; j < m; j++) map_put(hs[j], i, 1);
            mapped += m;
            LOG("[vk] pass rules: %s = %s (%d fragment shaders)\n", full, rows[rules[i].row].label, m);
            break;
        }
    }
    free(hs), free(ref), free(bn);
    return mapped;
}

// ---- AGL archives: every fragment stage (the NVN code header, shader program header type 5: what exec.c hashes as the
// fragment shader) of every matching program variation. A fragment code can be shared by several programs (identical
// code is stored once per archive and recurs across archives): fragment hashes of programs no rule names are kept,
// and a named hash that one of them also uses is counted (logged: turning the row off also changes that program).
static uint64_t *others;          // fragment hashes of AGL programs no name rule matched (this scan)
static size_t oth_n, oth_cap;
static void oth_add(uint64_t h) {
    if (oth_n == oth_cap) {
        size_t cap = oth_cap ? oth_cap * 2 : 4096;
        uint64_t *t = realloc(others, cap * sizeof *t);
        if (!t) return;
        others = t, oth_cap = cap;
    }
    others[oth_n++] = h;
}
static int u64cmp(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}
static int agl_rule(const AglVariation *v) {   // the first name rule this variation matches (-1: none)
    char full[256];
    snprintf(full, sizeof full, "%s/%s", v->archive, v->prog->name);
    for (int i = 0; i < nrules; i++) {
        if (rules[i].kind != M_NAME) continue;
        char pat[96];
        snprintf(pat, sizeof pat, "%s", rules[i].pat);
        char *br = strchr(pat, '['), *filter = NULL;
        if (br) {
            *br = 0, filter = br + 1;
            char *e = strchr(filter, ']');
            if (e) *e = 0;
        }
        if (!gfxhost__pr_glob(pat, strchr(pat, '/') ? full : v->prog->name)) continue;
        if (filter && !agl_combo_match(v->prog, v->combo, filter)) continue;
        return i;
    }
    return -1;
}
typedef struct { const char *prog; int n[MAX_RULES]; int mapped; } AglScan;   // (prog: the name inside the archive)
static void agl_log(AglScan *s, const char *archive) {
    for (int i = 0; s->prog && i < nrules; i++)
        if (s->n[i]) LOG("[vk] pass rules: %s/%s = %s (%d fragment shaders)\n", archive, s->prog, rows[rules[i].row].label, s->n[i]);
    memset(s->n, 0, sizeof s->n);
}
static void agl_var(const AglVariation *v, void *ctx) {
    AglScan *s = ctx;
    if (s->prog != v->prog->name) agl_log(s, v->archive), s->prog = v->prog->name;
    if (!v->nvn_header || v->sph_type != 5 || !v->code_hash) return;
    int r = agl_rule(v);
    if (r < 0) { oth_add(v->code_hash); return; }
    const Ent *e = map_get(v->code_hash);
    if (!e || e->rule != r + 1) s->n[r]++, s->mapped++;
    map_put(v->code_hash, r, 1);
}
int gfxhost__pr_scan_agl(const uint8_t *d, size_t n) {
    int any = 0;
    for (int i = 0; i < nrules; i++) any |= rules[i].kind == M_NAME;
    if (!any) return 0;
    AglScan s = {0};
    int rc = agl_bahs_each(d, n, agl_var, &s);
    if (rc < 0) {
        int nl = n > 0x150 ? (int)(n - 0x150 < 48 ? n - 0x150 : 48) : 0;   // (the archive's name, if the header got that far)
        LOG("[vk] pass rules: AGL shader archive '%.*s' skipped: %s\n", nl, nl ? (const char *)d + 0x150 : "", agl_error(rc));
        return 0;
    }
    agl_log(&s, (const char *)d + 0x150);
    return s.mapped;
}
// ---- particle effect archives (r90, vfx: rules): a VFXB file carries its shaders as BNSH containers (graphics and
// compute); every fragment stage of every container is mapped to the first vfx rule whose glob matches the file.
// name: the file's name without extension; archive: the .szs it is in (NULL: a loose .ptcl).
int gfxhost__pr_scan_vfx(const uint8_t *d, size_t n, const char *archive, const char *name) {
    if (n < 0x40 || memcmp(d, "VFXB", 4)) return 0;
    char full[256];
    snprintf(full, sizeof full, "%s/%s", archive ? archive : "", name);
    int r = -1;
    for (int i = 0; i < nrules && r < 0; i++)
        if (rules[i].kind == M_VFX && gfxhost__pr_glob(rules[i].pat, strchr(rules[i].pat, '/') ? full : name)) r = i;
    if (r < 0) return 0;
    uint64_t *hs = malloc(4096 * sizeof *hs);
    int mapped = 0, nb = 0;
    for (size_t i = 0; hs && i + 8 <= n; i += 8)
        if (!memcmp(d + i, "BNSH\0\0\0\0", 8)) {
            int m = bnsh_fs(d, n, i, hs, 4096);
            for (int j = 0; j < m; j++) map_put(hs[j], r, 4);
            mapped += m, nb++;
        }
    free(hs);
    LOG("[vk] pass rules: effects %s = %s (%d shader containers, %d fragment shaders)\n", archive ? full : name,
        rows[rules[r].row].label, nb, mapped);
    return mapped;
}
static const char *szs_base;   // (the .szs being scanned, for vfx globs; under mu)
static void szs_file(const char *name, const uint8_t *data, size_t size, void *ctx) {
    size_t l = strlen(name);
    if (size >= 4 && !memcmp(data, "VFXB", 4)) {
        const char *sl = strrchr(name, '/'), *b = sl ? sl + 1 : name, *dot = strrchr(b, '.');
        char base[128];
        snprintf(base, sizeof base, "%.*s", (int)(dot ? (size_t)(dot - b) : strlen(b)), b);
        *(int *)ctx += gfxhost__pr_scan_vfx(data, size, szs_base ? szs_base : "", base);
    } else if (l > 7 && !strcmp(name + l - 7, ".sharcb")) *(int *)ctx += gfxhost__pr_scan_agl(data, size);
    else if (l > 6 && !strcmp(name + l - 6, ".bfsha")) {
        char base[128];
        const char *sl = strrchr(name, '/');
        snprintf(base, sizeof base, "%.*s", (int)(l - 6 - (sl ? (size_t)(sl + 1 - name) : 0)), sl ? sl + 1 : name);
        *(int *)ctx += gfxhost__pr_scan_buf(data, size, base);
    }
}
int gfxhost__pr_scan_szs(const uint8_t *d, size_t n) {
    int mapped = 0;
    size_t un = agl_yaz0_size(d, n);
    if (!un) return agl_sarc_each(d, n, szs_file, &mapped) < 0 ? 0 : mapped;   // (a plain SARC)
    uint8_t *u = un <= (256u << 20) ? malloc(un) : NULL;
    if (u && agl_yaz0_decode(d, n, u, un)) agl_sarc_each(u, un, szs_file, &mapped);
    free(u);
    return mapped;
}
int gfxhost__pr_agl_shared(void) {     // named AGL hashes that a program without a rule also uses (after a scan)
    int k = 0;
    qsort(others, oth_n, sizeof *others, u64cmp);
    for (size_t i = 0; i < map_cap; i++)
        if (map[i].h && map[i].how == 1 && bsearch(&map[i].h, others, oth_n, sizeof *others, u64cmp)) k++;
    return k;
}
static void agl_scan_end(void) { free(others), others = NULL, oth_n = oth_cap = 0; }
// an .szs worth opening: a rule with no archive part, or one whose archive part matches its name
static bool want_archive(const char *base) {
    for (int i = 0; i < nrules; i++) {
        if (rules[i].kind != M_NAME && rules[i].kind != M_VFX) continue;
        const char *sl = strchr(rules[i].pat, '/');
        if (!sl) return true;
        char a[96];
        snprintf(a, sizeof a, "%.*s", (int)(sl - rules[i].pat), rules[i].pat);
        if (gfxhost__pr_glob(a, base)) return true;
    }
    return false;
}

typedef void (*file_fn)(const char *path, const char *base, const struct stat *sb, void *ctx);
static void walk(const char *dir, int depth, file_fn fn, void *ctx) {
    DIR *dd = depth < 8 ? opendir(dir) : NULL;
    if (!dd) return;
    // (sorted: the key and the log do not depend on the directory order)
    char **names = NULL;
    size_t nn = 0;
    for (struct dirent *e; (e = readdir(dd));) {
        if (e->d_name[0] == '.') continue;
        char **t = realloc(names, (nn + 1) * sizeof *names);
        if (!t) break;
        names = t, names[nn++] = strdup(e->d_name);
    }
    closedir(dd);
    for (size_t i = 1; i < nn; i++)
        for (size_t j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) { char *x = names[j]; names[j] = names[j - 1]; names[j - 1] = x; }
    for (size_t i = 0; i < nn; i++) {
        char p[1024];
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        struct stat sb;
        size_t l = strlen(names[i]);
        if (stat(p, &sb) == 0 && S_ISDIR(sb.st_mode)) walk(p, depth + 1, fn, ctx);
        else if ((l > 6 && !strcmp(names[i] + l - 6, ".bfsha")) || (l > 4 && !strcmp(names[i] + l - 4, ".szs")) ||
                 (l > 7 && !strcmp(names[i] + l - 7, ".sharcb")) || (l > 5 && !strcmp(names[i] + l - 5, ".ptcl"))) {
            char base[256];
            snprintf(base, sizeof base, "%s", names[i]);   // (base keeps the extension; scan_one strips it)
            fn(p, base, &sb, ctx);
        }
        free(names[i]);
    }
    free(names);
}
static void scan_one(const char *path, const char *file, const struct stat *sb, void *ctx) {
    char base[256];
    snprintf(base, sizeof base, "%s", file);
    char *dot = strrchr(base, '.');
    int kind = !strcmp(dot, ".bfsha") ? 0 : !strcmp(dot, ".szs") ? 1 : !strcmp(dot, ".ptcl") ? 3 : 2;
    *dot = 0;
    if (kind == 1 && !want_archive(base)) return;
    if (kind == 3) {   // (a loose effect archive: only with a vfx rule)
        bool any = false;
        for (int i = 0; i < nrules && !any; i++) any = rules[i].kind == M_VFX;
        if (!any) return;
    }
    FILE *f = fopen(path, "rb");
    if (!f || sb->st_size <= 0 || sb->st_size > (512 << 20)) { if (f) fclose(f); return; }
    uint8_t *d = malloc((size_t)sb->st_size);
    if (d && fread(d, 1, (size_t)sb->st_size, f) == (size_t)sb->st_size)
        *(int *)ctx += kind == 0 ? gfxhost__pr_scan_buf(d, (size_t)sb->st_size, base)
                     : kind == 1 ? (szs_base = base, gfxhost__pr_scan_szs(d, (size_t)sb->st_size))
                     : kind == 3 ? gfxhost__pr_scan_vfx(d, (size_t)sb->st_size, NULL, base)
                                 : gfxhost__pr_scan_agl(d, (size_t)sb->st_size);
    szs_base = NULL;
    free(d);
    fclose(f);
}
int gfxhost__pr_scan_dir(const char *romfs) {
    int mapped = 0;
    if (romfs && *romfs) walk(romfs, 0, scan_one, &mapped);
    int shared = gfxhost__pr_agl_shared();
    if (shared) LOG("[vk] pass rules: %d named fragment shaders are also used by AGL programs no rule names\n", shared);
    agl_scan_end();
    return mapped;
}
static void key_one(const char *path, const char *base, const struct stat *sb, void *ctx) {
    (void)path;
    uint64_t *k = ctx, v[2] = {(uint64_t)sb->st_size, (uint64_t)sb->st_mtime};
    *k = fnv(fnv(*k, base, strlen(base)), v, sizeof v);
}
uint64_t gfxhost__pr_key(const char *romfs) {
    uint64_t k = fnv(rules_fnv, "pass-rules 6", 12);   // (6: VFXB effect archives, vfx: rules; 5: AGL archives failing the layout / target test are skipped; 4: bfsha names map the full code hash too; 3: AGL maps the full code hash, not the exec.c window; 2: AGL .szs / .sharcb archives too)
    if (romfs && *romfs) walk(romfs, 0, key_one, &k);
    return k;
}

// ---- the cache (cache/pass_rules.map in the run folder): "# pass-rules 1 key <16 hex>", then "<hash> <label> name|sig|hash"
bool gfxhost__pr_cache_load(const char *path, uint64_t key) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char line[256];
    unsigned long long k = 0;
    bool ok = fgets(line, sizeof line, f) && sscanf(line, "# pass-rules 1 key %llx", &k) == 1 && k == key;
    while (ok && fgets(line, sizeof line, f)) {
        unsigned long long h;
        char label[32], how[8];
        if (sscanf(line, "%llx %31s %7s", &h, label, how) != 3) continue;
        int how_n = !strcmp(how, "name") ? 1 : !strcmp(how, "sig") ? 2 : !strcmp(how, "vfx") ? 4 : 3;
        for (int i = 0; i < nrules; i++)   // (the first rule of that label and kind)
            if (!strcmp(rows[rules[i].row].label, label) && (rules[i].kind == M_NAME) == (how_n == 1) &&
                (rules[i].kind == M_SIG) == (how_n == 2) && (rules[i].kind == M_VFX) == (how_n == 4)) { map_put(h, i, how_n); break; }
    }
    fclose(f);
    return ok;
}
bool gfxhost__pr_cache_save(const char *path, uint64_t key) {
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    fprintf(f, "# pass-rules 1 key %016llx\n", (unsigned long long)key);
    static const char *const how[5] = {"?", "name", "sig", "hash", "vfx"};
    for (size_t i = 0; i < map_cap; i++)
        if (map[i].h && map[i].how != 3)   // (hash rules stay in the rules file)
            fprintf(f, "%016llx %s %s\n", (unsigned long long)map[i].h, rows[rules[map[i].rule - 1].row].label, how[map[i].how]);
    bool ok = fclose(f) == 0;
    if (ok) { remove(path); ok = rename(tmp, path) == 0; }
    return ok;
}

// ---- lazy load and the draw-time question
#define CACHE_FILE "cache/pass_rules.map"
static uint64_t cache_key;
// The [video] ambient_occlusion item (settings_video.c) is the switch of every row with an ao rule: bound once the rules
// are read, started with its stored value; NXGLUE_DEBUG_TUNE=pass_effects still wins (read after it).
static bool row_has_ao(int row) {
    for (int i = 0; i < nrules; i++) if (rules[i].row == row && rules[i].act == PR_AO) return true;
    return false;
}
static void row_set(void *ctx, int32_t id, int32_t v);
static bool cls_ao(int c) {   // (r88: a native ao rule in class c)
    for (int i = 0; i < nrules; i++) if (rules[i].native && rules[i].act == PR_AO && rows[rules[i].row].cls == c) return true;
    return false;
}
static int class_on(int c, bool info);
static void ao_rows_put(int on) {   // (under mu; a class with a native ao rule: Native, or back to Game / Off as the row offers)
    for (int i = 0; i < nrows; i++) if (rows[i].cls < 0 && row_has_ao(i)) atomic_store(&rows[i].on, on);
    for (int c = 0; c < GFXHOST_PASS_CLASS_COUNT; c++) {
        if (!cls_ao(c)) continue;
        int want = on ? CV_NATIVE : cls_has(c, CV_GAME) ? CV_GAME : CV_OFF;
        if (class_on(c, (cls_info >> c) & 1) == want) continue;
        int idx = want == CV_OFF ? 0 : !cls_has(c, CV_OFF) ? want - 1 : want == CV_NATIVE && !cls_has(c, CV_GAME) ? 1 : want;
        row_set(NULL, ROW_CLASS + c, idx);
    }
    atomic_fetch_add(&gen, 1);
}
static void ao_set(int on) {
    pthread_mutex_lock(&mu);
    ao_rows_put(on);
    pthread_mutex_unlock(&mu);
    LOG("[vk] pass rules: ambient occlusion %s\n", on ? "on" : "off");
}
static int ao_get(void) {   // (any ao row on, or a class with a native ao rule Native; the rows hold atomics)
    for (int i = 0; i < nrows; i++) if (rows[i].cls < 0 && row_has_ao(i) && atomic_load(&rows[i].on)) return 1;
    for (int c = 0; c < GFXHOST_PASS_CLASS_COUNT; c++) if (cls_ao(c) && class_on(c, (cls_info >> c) & 1) == CV_NATIVE) return 1;
    return 0;
}
static void ao_bind(void) {      // (under mu; after the rules are parsed, before NXGLUE_DEBUG_TUNE=pass_effects)
    bool any = false;
    for (int i = 0; i < nrules; i++) any |= rules[i].act == PR_AO && (rows[rules[i].row].cls < 0 || rules[i].native);
    if (!any) return;
    int32_t want = gfxhost__sv_ao_bind(ao_set, ao_get);
    if (want >= 0) ao_rows_put(want != 0);
}
static void load_rules(void) {   // (under mu)
    if (ready) return;
    ready = 1;
    if (port_rules) gfxhost__pr_parse(port_rules);
    const char *path = gfxhost__getenv("GFXHOST_PASS_RULES");
    if (!path || !*path) {
        ao_bind();
        gfxhost__pr_effects(gfxhost__getenv("NXGLUE_DEBUG_TUNE:pass_effects"));
        if (nrules) LOG("[vk] pass rules: %d rules, %d rows (the port's table)\n", nrules, nrows);
        return;
    }
    FILE *f = fopen(path, "rb");
    if (!f) { LOG("[vk] GFXHOST_PASS_RULES=%s: cannot read it - the port's table only\n", path); return; }
    char *buf = calloc(1, 65537);
    size_t n = buf ? fread(buf, 1, 65536, f) : 0;
    fclose(f);
    if (buf) {
        buf[n] = 0;
        gfxhost__pr_parse(buf);
    }
    free(buf);
    ao_bind();
    gfxhost__pr_effects(gfxhost__getenv("NXGLUE_DEBUG_TUNE:pass_effects"));
    LOG("[vk] pass rules: %d rules, %d rows (the port's table and %s)\n", nrules, nrows, path);
}
static void resolve(void) {      // (under mu; first draw)
    load_rules();
    if (ready == 2) return;
    ready = 2;
    if (!nrules) return;
    const char *romfs = gfxhost__romfs_dir();
    cache_key = gfxhost__pr_key(romfs);
    if (gfxhost__pr_cache_load(CACHE_FILE, cache_key)) {
        LOG("[vk] pass rules: %zu fragment shaders from %s\n", map_n, CACHE_FILE);
        return;
    }
    int m = gfxhost__pr_scan_dir(romfs);
    LOG("[vk] pass rules: %d fragment shaders named in the game files (%s)\n", m, romfs ? romfs : "no romfs");
    mkdir("cache", 0755);
    gfxhost__pr_cache_save(CACHE_FILE, cache_key);
}
static bool ratio_ok(uint32_t w, uint32_t h, uint32_t den, const PassDraw *d) {   // (within one texel: 1080 / 8 = 135)
    if (!w || !d->main_w) return false;
    uint32_t ew = d->main_w / den, eh = d->main_h / den;
    return w + 1 >= ew && w <= ew + 1 && h + 1 >= eh && h <= eh + 1;
}
static bool sig_match(const Sig *g, const PassDraw *d) {
    if (g->rt_kind == 1) {
        if (!ratio_ok(d->rt_w, d->rt_h, g->rt_den, d)) return false;
    } else if (g->rt_kind == 2 && (d->rt_w != g->rt_w || d->rt_h != g->rt_h)) return false;
    if (g->fmt && d->fmt != g->fmt) return false;
    for (int i = 0; i < 4; i++)
        if (g->tden[i] && !ratio_ok(d->tex_w[i], d->tex_h[i], g->tden[i], d)) return false;
    if (g->tex >= 0 && (int)d->ntex != g->tex) return false;
    if (g->tex_min >= 0 && (int)d->ntex < g->tex_min) return false;
    if (g->blend >= 0 && d->blend != g->blend) return false;
    if (g->full && !d->full) return false;
    if (g->tri && d->vcount != 3) return false;
    if (g->quad && d->vcount != 4 && d->vcount != 6) return false;
    if (g->present && !d->present) return false;
    return true;
}
bool gfxhost__pass_rules_none(void) { return ready && !nrules; }
// the class's value as its row shows it (r84 on / off; r88 CV_*), and whether one rule acts now
static int class_on(int c, bool info) {
    int m = atomic_load(&fx_master);
    if (m == GFXHOST_PASS_FX_GAME) return cls_norm(c, cls_def[c]);
    if (m == GFXHOST_PASS_FX_CUSTOM || info || (gfxhost__pass_classes[c].flags & PCF_KEEP)) return cls_norm(c, atomic_load(&cls_on[c]));
    return cls_has(c, CV_OFF) ? CV_OFF : cls_norm(c, atomic_load(&cls_on[c]));   // (r88: a class that cannot be removed keeps its value)
}
static bool rule_acts(const Rule *r) {   // (a removed effect acts while its row is off; an added one (ao) while it is on)
    const PRow *w = &rows[r->row];
    if (w->cls < 0) return r->act == PR_AO ? atomic_load(&w->on) : !atomic_load(&w->on);
    if (atomic_load(&fx_master) == GFXHOST_PASS_FX_GAME && !r->native && !(cls_nat >> w->cls & 1))   // (r84: the label's own default)
        return r->act == PR_AO ? w->def : !w->def;
    int v = class_on(w->cls, r->info);
    if (r->native) return v == CV_NATIVE;   // (r88: our replacement)
    return r->act == PR_AO ? v != CV_OFF : v != CV_GAME;   // (r88: Native replaces the game's pass: its removals act too)
}
int gfxhost__pass_action(uint64_t h, const PassDraw *d) {
    if (ready && !nrules) return PR_NONE;   // (no rules file: one test)
    pthread_mutex_lock(&mu);
    if (ready != 2) resolve();
    int act = PR_NONE;
    const Ent *e = map_get(h);
    if (!e && sig_rules && d && chk_add(h))
        for (int i = 0; i < nrules; i++)
            if (rules[i].kind == M_SIG && sig_match(&rules[i].sig, d)) {
                map_put(h, i, 2);
                e = map_get(h);
                LOG("[vk] pass rules: fs %016llx = %s (signature)\n", (unsigned long long)h, rows[rules[i].row].label);
                if (cache_key) gfxhost__pr_cache_save(CACHE_FILE, cache_key);
                break;
            }
    if (e) {
        const Rule *rl = &rules[e->rule - 1];
        if (rule_acts(rl)) {
            act = rl->act;
            if (act == PR_AUTO) act = d && d->blend ? PR_DROP : PR_COPY;   // (blends onto its target: drop)
        }
    }
    pthread_mutex_unlock(&mu);
    return act;
}
uint32_t gfxhost__pass_gen(void) { return atomic_load(&gen); }
const char *gfxhost__pass_label(uint64_t h) {
    const Ent *e = map_get(h);
    return e ? rows[rules[e->rule - 1].row].label : NULL;
}

// ---- the menu rows (include/gfxhost_passes.h)
static int32_t row_get(void *ctx, int32_t id) {
    (void)ctx;
    if (id == ROW_MASTER) return atomic_load(&fx_master);
    if (id >= ROW_CLASS && id < ROW_CLASS + GFXHOST_PASS_CLASS_COUNT) {
        int c = id - ROW_CLASS, v = class_on(c, (cls_info >> c) & 1);
        if (!(cls_nat >> c & 1)) return v;   // (a TOGGLE: 0 off, 1 on)
        return v == CV_OFF ? 0 : !cls_has(c, CV_OFF) ? v - 1 : v == CV_NATIVE && !cls_has(c, CV_GAME) ? 1 : v;   // (the row's own list)
    }
    return id >= 0 && id < nrows ? atomic_load(&rows[id].on) : 0;
}
static void master_set(int m) {
    atomic_store(&fx_master, m);
    atomic_fetch_add(&gen, 1);
    LOG("[vk] pass rules: post effects %s\n", m == GFXHOST_PASS_FX_OFF ? "off" : m == GFXHOST_PASS_FX_CUSTOM ? "custom" : "game");
}
static void row_set(void *ctx, int32_t id, int32_t v) {
    (void)ctx;
    if (id == ROW_MASTER) {
        if (v >= GFXHOST_PASS_FX_GAME && v <= GFXHOST_PASS_FX_OFF && cls_mask) master_set(v);
        return;
    }
    if (id >= ROW_CLASS && id < ROW_CLASS + GFXHOST_PASS_CLASS_COUNT && (cls_mask >> (id - ROW_CLASS) & 1)) {
        int c = id - ROW_CLASS;
        if (cls_nat >> c & 1) {   // (r88 CHOICE: the index in the row's own list -> the value)
            v = !cls_has(c, CV_OFF) ? v + 1 : !cls_has(c, CV_GAME) && v ? CV_NATIVE : v;
            if (v < CV_OFF || v > CV_NATIVE || !cls_has(c, v)) return;
        } else v = v ? CV_GAME : CV_OFF;
        if (atomic_load(&fx_master) != GFXHOST_PASS_FX_CUSTOM) {   // (a class row changed under Game / Off: Custom,
            for (int k = 0; k < GFXHOST_PASS_CLASS_COUNT; k++)     //  starting from what the rows show now)
                if (cls_mask >> k & 1) atomic_store(&cls_on[k], class_on(k, (cls_info >> k) & 1));
            master_set(GFXHOST_PASS_FX_CUSTOM);
        }
        atomic_store(&cls_on[c], v);
        atomic_fetch_add(&gen, 1);
        LOG("[vk] pass rules: class %s %s\n", gfxhost__pass_classes[c].key, v == CV_NATIVE ? "native" : v ? "on" : "off");
        return;
    }
    if (id < 0 || id >= nrows) return;
    atomic_store(&rows[id].on, v != 0);
    atomic_fetch_add(&gen, 1);
    LOG("[vk] pass rules: %s %s\n", rows[id].label, v ? "on" : "off");
}
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_set_rules(struct GfxhostInstance *inst, const char *text) {
    (void)inst;
    pthread_mutex_lock(&mu);
    uint32_t n = 0;
    if (!ready && text) {
        port_rules = strdup(text);
        load_rules();
        n = (uint32_t)nrules;
    } else if (ready) LOG("[vk] pass rules: gfxhost_pass_set_rules after the rules were read: ignored\n");
    pthread_mutex_unlock(&mu);
    return n;
}
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_set_effects(struct GfxhostInstance *inst, const char *effects) {
    (void)inst;
    pthread_mutex_lock(&mu);
    load_rules();
    uint32_t n = (uint32_t)gfxhost__pr_effects(effects);
    const char *env = gfxhost__getenv("NXGLUE_DEBUG_TUNE:pass_effects");
    if (env && *env) gfxhost__pr_effects(env);   // (the environment wins)
    pthread_mutex_unlock(&mu);
    return n;
}
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_rows(struct GfxhostInstance *inst, GfxhostMenuRow *out, uint32_t cap) {
    (void)inst;
    pthread_mutex_lock(&mu);
    load_rules();
    uint32_t n = 0;
    if (cls_mask && n < cap && out)   // (r84: the master, then the classes present, then the rows without a class)
        out[n++] = (GfxhostMenuRow){.size = sizeof *out, .type = GFXHOST_MENU_CHOICE, .id = ROW_MASTER,
                                    .label = gfxhost__pass_fx_label, .choices = gfxhost__pass_fx_names, .choice_count = 3,
                                    .get = row_get, .set = row_set};
    for (int k = 0; k < GFXHOST_PASS_CLASS_COUNT && n < cap && out; k++) {
        int c = gfxhost__pass_class_order[k];
        if (!(cls_mask >> c & 1)) continue;
        GfxhostMenuRow w = {.size = sizeof *out, .type = GFXHOST_MENU_TOGGLE, .id = ROW_CLASS + c,
                            .label = gfxhost__pass_classes[c].text, .get = row_get, .set = row_set};
        if (cls_nat >> c & 1) {   // (r88: Off / Game / Native, the values this port's rules make possible)
            bool o = cls_has(c, CV_OFF), g = cls_has(c, CV_GAME);
            w.type = GFXHOST_MENU_CHOICE;
            w.choices = o && g ? gfxhost__pass_cls_names_ogn : g ? gfxhost__pass_cls_names_gn : gfxhost__pass_cls_names_on;
            w.choice_count = o && g ? 3 : 2;
        }
        out[n++] = w;
    }
    for (int i = 0; i < nrows && n < cap && out; i++)
        if (rows[i].cls < 0)
            out[n++] = (GfxhostMenuRow){.size = sizeof *out, .type = GFXHOST_MENU_TOGGLE, .id = i, .label = rows[i].text,
                                        .get = row_get, .set = row_set};
    pthread_mutex_unlock(&mu);
    return n;
}
GFXHOST_SO_EXPORT int32_t gfxhost_pass_fx(struct GfxhostInstance *inst, int32_t mode) {
    (void)inst;
    pthread_mutex_lock(&mu);
    load_rules();
    if (mode >= GFXHOST_PASS_FX_GAME && mode <= GFXHOST_PASS_FX_OFF && cls_mask && mode != atomic_load(&fx_master)) master_set(mode);
    int32_t m = atomic_load(&fx_master);
    pthread_mutex_unlock(&mu);
    return m;
}
GFXHOST_SO_EXPORT uint32_t gfxhost_pass_class_mask(struct GfxhostInstance *inst) {
    (void)inst;
    pthread_mutex_lock(&mu);
    load_rules();
    uint32_t m = cls_mask;
    pthread_mutex_unlock(&mu);
    return m;
}
GFXHOST_SO_EXPORT const char *gfxhost_pass_effects(struct GfxhostInstance *inst) {
    (void)inst;
    static char buf[MAX_ROWS * 32 + 40 * GFXHOST_PASS_CLASS_COUNT];
    size_t o = 0;
    buf[0] = 0;
    int m = atomic_load(&fx_master);
    if (m != GFXHOST_PASS_FX_GAME) o += (size_t)snprintf(buf, sizeof buf, "fx=%s", m == GFXHOST_PASS_FX_OFF ? "off" : "custom");
    for (int c = 0; c < GFXHOST_PASS_CLASS_COUNT && o < sizeof buf; c++) {   // (Custom values are kept under Game / Off too)
        if (!(cls_mask >> c & 1)) continue;
        int on = cls_norm(c, atomic_load(&cls_on[c]));
        if (on == cls_norm(c, cls_def[c])) continue;
        o += (size_t)snprintf(buf + o, sizeof buf - o, "%sfx_%s=%s", o ? "," : "", gfxhost__pass_classes[c].key,
                              on == CV_NATIVE ? "native" : on ? "on" : "off");
    }
    for (int i = 0; i < nrows && o < sizeof buf; i++) {
        if (rows[i].cls >= 0) continue;
        int on = atomic_load(&rows[i].on);
        if (on == rows[i].def) continue;
        o += (size_t)snprintf(buf + o, sizeof buf - o, "%s%s=%s", o ? "," : "", rows[i].label, on ? "on" : "off");
        if (o >= sizeof buf) break;
    }
    return buf;
}
