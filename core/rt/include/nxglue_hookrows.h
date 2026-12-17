// nxglue_hookrows.h: hook rows as data (core/rt CONTRACTS 16; ports-as-data S1, owner 12-13 plan
// research/ports-as-data-20261213.md). A port's hand-written `runtime/hooks.tsv` names game sites (guest symbol or
// module offset, first words checked, gated by the main's build id) and a library KIND for each; no port C:
//   catchup_tick  the game's fixed logic tick for the catch-up driver (core/rt binder nxrt_catchup_install)
//   skip_if       the site's body is skipped (the call returns at once) while a values-table row is on
//   write_while   before the site's body runs, a typed value is written at a pointer chain from an argument register
//                 (optionally over a counted array of entries) while a condition holds (a values row, or the game's
//                 own dynamic resolution held off: `drs_off`, gfx-host gfxhost_game_drs_off)
//   ortho_widen   before the site (a game's orthographic projection update) runs, a 16:9 projection's left / right are
//                 widened about their centre to the window's shape (core/port nxglue_wide_aspect; Hor+ under Aspect fill)
// and the game render size kinds (ports-as-data S2; CONTRACTS 16.1, nxrt_game_size_* below): the game's own size is
// handed to gfx-host's Resolution pick (gfxhost_game_size_pick, bound at install) and the picked size written back:
//   field_writer   the game writes its scene size to two fields: after the site's body (hook form: from= / chain= find
//                  the object) or where its patch rows call nxrt_game_size_field (site `-`, the patch form; `live`:
//                  a later pick change re-writes the fields from the game tick)
//   scale_at_patch the game's scene size / dynamic-resolution scale is scaled by the pick's fraction of the base size
//                  where its patch rows call nxrt_game_size_scale / _cap_f32 / _floor_f32 (site `-`)
//   level_table    a table of int32 per resolution level (sizes, or level numbers) in the game's data, rewritten once
//                  at install so no level is larger than the pick (site = the table, expect = its first words)
// The table is parsed here (settings init, no guest needed); the port's link installs the rows at kernel ready through
// the binder (nxglue_rt_hooks.h nxrt_hook_rows_install, before the port's on_boot). Rows resolve once at install into a
// trampoline context: nothing is parsed at call time.
// Format (tab-separated; `#` lines are comments; one header comment line by convention):
//   build   site                         expect           kind          arg    name
//   <16+ hex digits of the main's build id | *>  <symbol | [module+]0xOFF>  <- | w,w,.. (hex, up to 4)>  <kind>
//   <arg | ->  <log name>
// write_while arg: space-separated keys
//   when=<drs_off | value id>   from=x<0..7> (default x0)   chain=<off>[,<off>..] (each step p = u64 [p + off], up to 4)
//   test=<type>@<off>&<mask> (skip unless the bits are set)   count=<type>@<off> array=@<off> stride=<n> max=<n>
//   (the entries: [p + array] + i * stride, i < min(count, max))   field=<type>@<off> set=<value>
//   range=<lo>..<hi> (write only where the field reads strictly between lo and hi)   types u8 u16 u32 u64 f32
// ortho_widen arg: space-separated keys   from=x<0..7> (default x0)   chain=<off>[,<off>..]   tb=@<off> ({top, bottom}
//   f32)   lr=@<off> ({left, right} f32)   caller=0x<main off> (optional: the return address of the game's main camera's
//   update; the player knob <P>_WIDE_ORTHO=caller widens only that one, =off none, default all)
// field_writer arg: w=<int type>@<off> h=<int type>@<off> [unit=<n>] (the fields count unit pixels; default 1)
//   hook form only: [from=x<n>] [chain=<off>,..] (as write_while); patch form only: [live]
// scale_at_patch arg: base=<W>x<H> (the size the game's numbers are for) [min=<f>] (lowest fraction, default 0.25)
//   [floor=<f>] (nxrt_game_size_floor_f32: the fraction, at most f)
// level_table arg: base=<W>x<H> axis=<w|h> size=<a>-<b> (level L is a - b*L pixels on the axis) entries=<n> (1..32)
//   holds=<size|level>  size: entry i holds size(i) (checked), entries write=<i>..<j> (default all) take size(max(i, P))
//   level: entry i holds was=<v>,.. (n values, checked) and takes min(v + P, max); P = the first level at or below the
//   pick (at most max=<L>, default entries - 1). Nothing is written while the pick is the base size or larger.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define NXRT_HOOKROWS_MAX_ROWS   32u
#define NXRT_HOOKROWS_MAX_BYTES  16384u
#define NXRT_HOOKROWS_OK          0
#define NXRT_HOOKROWS_NONE        1     // no table (NULL / empty / comments only)
#define NXRT_HOOKROWS_E_PARSE    -2     // a bad row: one log line names the line and column; nothing loaded
#define NXRT_HOOKROWS_E_FULL     -3     // more than NXRT_HOOKROWS_MAX_ROWS rows
#define NXRT_HOOKROWS_E_SIZE     -4     // larger than NXRT_HOOKROWS_MAX_BYTES

#define NXRT_HOOKROW_CATCHUP_TICK 1u
#define NXRT_HOOKROW_SKIP_IF      2u
#define NXRT_HOOKROW_WRITE_WHILE  3u
#define NXRT_HOOKROW_ORTHO_WIDEN  4u
#define NXRT_HOOKROW_FIELD_WRITER 5u     // S2 game size (CONTRACTS 16.1)
#define NXRT_HOOKROW_SCALE_AT_PATCH 6u
#define NXRT_HOOKROW_LEVEL_TABLE  7u
#define NXRT_HOOKROW_SCALE_ARG   8u     // play-tables 12-15: a values row's percent scales an int argument
#define NXRT_HOOKROW_LEVELS_MAX   32u

#define NXRT_HOOKROW_WHEN_VALUE   1u    // a values-table row (value_id) is on
#define NXRT_HOOKROW_WHEN_DRS_OFF 2u    // the game's own dynamic resolution is held off (the library setting)

#define NXRT_HOOKROW_T_U8  1u
#define NXRT_HOOKROW_T_U16 2u
#define NXRT_HOOKROW_T_U32 4u
#define NXRT_HOOKROW_T_U64 8u
#define NXRT_HOOKROW_T_F32 0x14u

typedef struct NxrtHookRow {
    uint32_t kind;                 // NXRT_HOOKROW_*
    uint32_t any_build;            // 1: every build (build `*`)
    uint8_t build[8];              // else: the main's build id (first 8 bytes)
    const char *module;            // NULL: main
    const char *symbol;            // the site by guest symbol, or NULL: offset
    uint64_t offset;
    uint32_t expect[4], nexpect;
    const char *name;              // log name
    uint32_t when;                 // skip_if / write_while: NXRT_HOOKROW_WHEN_*
    const char *value_id;          // NXRT_HOOKROW_WHEN_VALUE: the values row id
    // write_while
    uint32_t from;                 // argument register x<from>
    uint32_t nchain;
    uint64_t chain[4];
    uint32_t test_type; uint64_t test_off, test_mask;   // test_type 0: no test
    uint32_t count_type; uint64_t count_off, array_off, stride; uint32_t max;   // count_type 0: one target
    uint32_t field_type; uint64_t field_off;
    double set_f; int64_t set_i;
    uint32_t has_range; double lo, hi;
    // ortho_widen (from / chain as above): {top, bottom} f32 at tb_off, {left, right} f32 at lr_off; caller: a main
    // offset, the return address of the one projection that is the game's main camera (has_caller 0: none)
    uint64_t tb_off, lr_off, caller; uint32_t has_caller;
    // S2 game size (field_writer, scale_at_patch, level_table; from / chain above serve field_writer's hook form)
    uint32_t patch;                // site `-`: no hook site; the port's patch rows call nxrt_game_size_*
    uint32_t base_w, base_h;       // scale_at_patch, level_table
    uint32_t w_type, h_type; uint64_t w_off, h_off; uint32_t unit, live;   // field_writer
    double min_frac, floor_frac; uint32_t has_floor;                        // scale_at_patch
    uint32_t axis_h, holds_level, entries, write_lo, write_hi, top_max;    // level_table
    int32_t size_a, size_b, was[NXRT_HOOKROW_LEVELS_MAX];
    // scale_arg (CONTRACTS 16.2): the argument register arg_reg (arg_w: its low 32 bits, signed), clamped to arg_min /
    // arg_max when given (has_min / has_max)
    uint32_t arg_reg, arg_w, has_min, has_max;
    int64_t arg_min, arg_max;
} NxrtHookRow;

int32_t nxrt_hookrows_parse(const char *text, size_t len, const char *name);   // replaces the table; NXRT_HOOKROWS_*
void nxrt_hookrows_unload(void);
const NxrtHookRow *nxrt_hookrows(uint32_t *count);       // the parsed rows (NULL, 0: none)
bool nxrt_hookrow_applies(const NxrtHookRow *r, const uint8_t *build_id);   // the row is for this build (8 bytes)
bool nxrt_hookrows_drs_lever(void);                       // a write_while row holds the game's DRS (`when=drs_off`)
// the row's values-row condition (WHEN_VALUE): nxrt_cheat_get of the row's id (the handle looked up once; no row: 0)
int32_t nxrt_hookrow_value(const NxrtHookRow *r);
// write_while: walks the chain from regs[from] and writes; returns the fields written (0: a NULL link, the test unset,
// nothing in range). Guest addresses (nxrt_g2h). The condition is the caller's.
uint32_t nxrt_hookrow_write(const NxrtHookRow *r, const uint64_t *regs, uint32_t nregs);
// ortho_widen: walks the chain from regs[from]; a projection that is 16:9 (width / height within 1.76..1.80) gets
// {left, right} widened about their centre to the shape want (only when want is wider by more than 0.01 and below
// 4.1). Returns 1 written (info = {the old shape, the new left, the new right}), 0 not (a NULL link, not 16:9, want
// not wider). Guest addresses (nxrt_g2h); the caller check and the knob are the binder's.
// scale_arg: v scaled by the values row's percent pct (pct <= 0 or 100: v unchanged; else v x pct / 100 rounded to
// nearest, then clamped to the row's min= / max= when the scaled value moved past them; a w register's result is its
// int32 value). Returns the new register value (a w register: zero-extended, as the CPU's own 32-bit write).
uint64_t nxrt_hookrow_scale(const NxrtHookRow *r, uint64_t reg, int32_t pct);
uint32_t nxrt_hookrow_ortho(const NxrtHookRow *r, const uint64_t *regs, uint32_t nregs, float want, float info[3]);

// ---- the game render size (S2; CONTRACTS 16.1; src/gamesize.c). gfx-host's pick and generation are bound by the
// binder at install (core/rt does not link gfx-host); unbound, every size stays the game's own (as "no ladder").
typedef uint32_t (*NxrtGameSizePick)(uint32_t req_w, uint32_t req_h, uint32_t *w, uint32_t *h);   // 1: picked
typedef uint32_t (*NxrtGameSizeGen)(void);
void nxrt_game_size_bind(NxrtGameSizePick pick, NxrtGameSizeGen gen);
// each boot at kernel ready (nxrt_hook_rows_install), the main loaded for build_id (8 bytes; NULL: `*` rows only):
// forgets the last request / object / fraction and rewrites the level tables; returns the level tables written
uint32_t nxrt_game_size_install(const uint8_t *build_id);
// level_table: one row's table at guest address addr checked and rewritten (install resolves the address and its
// expect words; tests call it directly); returns 1 when written
uint32_t nxrt_game_size_table(const NxrtHookRow *r, uint64_t addr);
// field_writer hook form, after the site's body (regs: x0.. as they were before the body)
void nxrt_game_size_after(const NxrtHookRow *r, const uint64_t *regs, uint32_t nregs);
// the patch rows' calls (the game code library resolves them in the app; the running build's first row of the kind):
//   field: *w x *h (the game's request, in field units) -> the pick; obj = the object whose fields the patch stores
//   scale: v (a size in pixels) times the fraction (rounded, at least 1); f >= 1 or v <= 0 (as int32): v
//   cap_f32: a float scale (bits) capped at the fraction; floor_f32: the fraction, at most floor= (bits)
#define NXRT_GAMESIZE_EXPORT __attribute__((visibility("default")))
NXRT_GAMESIZE_EXPORT void nxrt_game_size_field(uint64_t obj, uint64_t *w, uint64_t *h);
NXRT_GAMESIZE_EXPORT uint32_t nxrt_game_size_scale(uint32_t v);
NXRT_GAMESIZE_EXPORT uint32_t nxrt_game_size_cap_f32(uint32_t bits);
NXRT_GAMESIZE_EXPORT uint32_t nxrt_game_size_floor_f32(void);
// `live` (field_writer patch form): the game tick (core/port, once per presented frame) re-picks the last request
// every 30 frames when the pick's generation moved and writes the fields of the last object
bool nxrt_game_size_live(void);
void nxrt_game_size_tick(uint64_t frame);

#ifdef __cplusplus
}
#endif
