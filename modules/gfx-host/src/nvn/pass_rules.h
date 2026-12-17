// pass_rules.c: named post-pass rules (include/gfxhost_passes.h). Internal calls for exec.c and tests/core.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { PR_NONE = 0, PR_DROP = 1, PR_COPY = 2, PR_UP = 3, PR_AO = 4, PR_UPIN = 5, PR_UPIN_NOAA = 6, PR_UP_NOAA = 7, PR_AUTO = 8, PR_ZERO = 9, PR_ONE = 10 };   // (PR_UP / PR_UP_NOAA: exec_copy.c pass_skip_up; PR_AO: exec_ao.c pass_ao; PR_UPIN*: pass_upin;
                                                                         // PR_AUTO: rules only, never returned: drop a blended draw, else copy; PR_ZERO / PR_ONE: exec_draw.c
                                                                         // pass_skip_fill, the target gets 0 / 1 instead of the draw)
// the standard effect classes (pass_classes.c; include/gfxhost_passes.h GFXHOST_PASS_CLASS_*)
enum { PCF_KEEP = 1 };      // master Off leaves the class as its row says (colour grading)
typedef struct { const char *key, *text; int flags; } PassClass;
extern const PassClass gfxhost__pass_classes[];
extern const int gfxhost__pass_class_order[];          // the menu's order of the classes (r88)
extern const char *const gfxhost__pass_cls_names_ogn[3], *const gfxhost__pass_cls_names_gn[2], *const gfxhost__pass_cls_names_on[2];
extern const char *const gfxhost__pass_fx_names[3];   // the master row's choices
extern const char gfxhost__pass_fx_label[];            // the master row's label
int gfxhost__pass_class_find(const char *key);         // -1: not a class key
typedef struct {            // the draw a fragment shader is first seen in (exec.c draw_), for signature rules
    uint32_t rt_w, rt_h;    // colour target 0 (guest size; 0: none)
    uint32_t main_w, main_h;// the largest colour target seen so far (the scene's size)
    uint32_t fmt;           // colour target 0's NVN format
    uint32_t ntex;          // fragment textures
    uint32_t tex_w[4], tex_h[4]; // the first four of them (guest size; 0: none)
    uint32_t vcount;        // vertices of the draw
    int blend;              // 0 off, 1 additive (dst factor ONE), 2 alpha (dst ONE_MINUS_SRC_ALPHA), 3 other
    bool full;              // the viewport covers the whole target
    bool present;           // the target is a presented image
} PassDraw;

// draw time (render thread): the action for this fragment shader now (0 = draw it). The first call reads
// GFXHOST_PASS_RULES / NXGLUE_DEBUG_TUNE=pass_effects, then the cache or the game files (gfxhost__romfs_dir).
int gfxhost__pass_action(uint64_t fs_hash, const PassDraw *d);
bool gfxhost__pass_rules_none(void);          // draw time: true once the first gfxhost__pass_action found no rules (skip building a PassDraw)
uint32_t gfxhost__pass_gen(void);              // changes when a row is toggled (re-ask the cached action)
const char *gfxhost__pass_label(uint64_t fs_hash);  // the rule label a hash resolved to (NULL: none)

// tests
void gfxhost__pr_reset(void);
int gfxhost__pr_parse(const char *text);       // rules; returns their count (bad lines are logged and skipped)
int gfxhost__pr_effects(const char *s);        // NXGLUE_DEBUG_TUNE=pass_effects form; returns labels it set
int gfxhost__pr_scan_buf(const uint8_t *d, size_t n, const char *archive);  // name rules over one archive: hashes mapped
int gfxhost__pr_scan_agl(const uint8_t *d, size_t n);  // name rules over one AGL compiled archive (.sharcb): hashes mapped
int gfxhost__pr_scan_szs(const uint8_t *d, size_t n);  // one .szs (Yaz0 or plain SARC; .sharcb and .bfsha inside)
int gfxhost__pr_scan_vfx(const uint8_t *d, size_t n, const char *archive, const char *name);  // (r90) one VFXB effect archive: vfx rules
int gfxhost__pr_agl_shared(void);              // named AGL fragment hashes also used by programs no rule names
int gfxhost__pr_scan_dir(const char *romfs);   // every *.bfsha, *.szs, *.sharcb, *.ptcl under it: hashes mapped
uint64_t gfxhost__pr_key(const char *romfs);   // the cache key: the rules + the archives' names, sizes, times
bool gfxhost__pr_cache_load(const char *path, uint64_t key);
bool gfxhost__pr_cache_save(const char *path, uint64_t key);
int gfxhost__pr_mapped(void);                  // resolved hashes
void gfxhost__pr_set_ready(void);              // (tests: skip the lazy load)
bool gfxhost__pr_glob(const char *pat, const char *s);
