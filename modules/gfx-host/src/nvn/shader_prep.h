// SPDX-License-Identifier: MIT
// From LAS Recomp runtime/nvn/shader_prep.h (Copyright (c) 2026 Peiikai, MIT: LICENSE.LASRecomp), with gfx-host changes.
// Shader preparation (first launch): the game's shader variants are translated, compiled and built into pipelines
// before the game starts, so a first visit anywhere has no compile hitch or pop-in. The approach follows
// SuperMarioWonderRecomp's ahead-of-time shaders (github.com/BelmanteGu/SuperMarioWonderRecomp).
//
// What ships is only a list of variant records (runtime/nvn/shader_variants.txt): pipeline / compute state in NVN terms
// (formats, vertex layout, blend state, ...) plus each shader's identity as a one-way hash of its code bytes. No
// shader code ships in any form: the code is found by that hash in the player's own game files (the BNSH shader
// containers in the romfs' shader archives, effects and UI archives, and in the main module's data), and each backend
// builds the variants on the player's machine through the same code its draws use. The objects are kept for the game,
// which finds them by content at first use (code addresses differ from run to run). Anything the list misses still
// compiles at first use (asynchronously, as before) and is logged as a first visit.
//
// The start screen runs it once the game files are set up or updated (runtime/ui/launcher.mm: a progress bar and
// Skip), and on every later start in the background (warm system shader caches: well under a second here); a PLAY
// before that is done shows the same bar. One run at a time. Later
// (phase 2): a Metal binary archive and periodic Vulkan pipeline cache saves (renderer_prepare_end), and a tag that
// invalidates them when the translator changes.
//
// NXGLUE_DEBUG_TEST=record_keys=<file> (dev): every program / pipeline / compute variant the game builds is appended to <file>
// (one line each, deduplicated), e.g. during a shader tour (the port's SHADER_TOUR, runtime/ui/shader_tour.mm).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SR_FLIP_Y = 1, SR_DEPTH_MINUS_ONE = 2, SR_FLIP_X = 4 };

typedef struct ShaderRec {
    char kind;               // 'G' graphics pipeline, 'C' compute program
    uint64_t vs, fs;         // code hashes (shader_code_hash); compute: vs
    uint8_t flags;           // SR_*: lower-left window origin, NVN depth mode [-1, 1], mirrored composite
    uint8_t nattrib, nstream, ncolor;
    uint32_t attrib[16];     // NVN vertex attribute state: format | stream << 8 | offset << 13
    uint32_t stream[16][2];  // vertex stream stride, divisor
    uint32_t color[8];       // render target texture formats (0: no target)
    uint32_t cview[8];       // render target view formats (0: the texture's own)
    uint32_t depth;          // depth / stencil target format (0: none)
    uint32_t samples;        // samples of the targets (1: single-sampled)
    uint32_t channel_mask;   // color write masks, 4 bits per target
    uint8_t blend_on;        // blending enabled, 1 bit per target
    uint8_t blend[8][8];     // NVN blend state per target (zero where blending is off)
    uint8_t a2c;             // alpha to coverage
    uint8_t topo;            // primitive class: 0 points, 1 lines, 2 triangles
    uint8_t poly_fill;       // bit 0 filled polygons (0: lines), bit 1 depth clamp (nvnCommandBufferSetDepthClamp)
    uint32_t local[3];       // compute: local size
} ShaderRec;

// The record's text form (one line, no newline) and back
void shader_rec_format(const ShaderRec *r, char *out, size_t n);
bool shader_rec_parse(const char *line, ShaderRec *r);

// One-way hash of a shader's code bytes: what identifies a shader in the records
uint64_t shader_code_hash(const uint8_t *code, size_t n);
struct NvnShaderStage;
uint64_t shader_stage_hash(const struct NvnShaderStage *s);  // its code up to the end of its constants; 0: unknown
uint8_t shader_topo_class(uint32_t mode);                     // NVN draw mode -> ShaderRec.topo
// NXGLUE_DEBUG_TRACE=dump_shaders=<folder> (off by default): write the stage to <folder>/<hash>.<stage>.nvsh once (shader_dump.c)
void gfxhost__shader_dump_stage(const struct NvnShaderStage *s);

// Stale-program check. The in-process program and compute lookups are keyed by guest code address. Each program
// keeps a fingerprint of the code it was built from (its full hash, taken once, plus its length and a few sampled
// words); every bind compares only the length and the sampled words. A game can load new code at an address that
// held other code (a level's shaders into a reused pool): the lookups then treat the hit as a miss and find or build
// the program of the new code (exec.c, the alias tables), so an old program is never drawn for new code.
// The first 16 mismatches log "[shader] stale program: ...".
typedef struct ShaderFp {
    uint64_t hash;   // shader_stage_hash when taken
    uint32_t len;    // bytes hashed (code up to the end of its constants)
    uint32_t w[4];   // sampled words
    uint8_t state;   // 0 not taken, 1 checking, 2 off (no constants to bound the code)
    uint8_t told;    // (a mismatch was logged)
} ShaderFp;
// Takes the fingerprint on first use, compares it after that. false: the code under the address is not the code the
// fingerprint was taken from (true when it can't tell). stage: "vs", "fs", "cs" (for the log)
bool shader_fp_check(ShaderFp *fp, const struct NvnShaderStage *s, const char *stage);

// (NXGLUE_DEBUG_TEST=record_keys, the player's own list) note a variant the game builds; cheap when recording is off
bool shader_rec_recording(void);
void shader_rec_note(const ShaderRec *r);

// ---- the player's own list (runtime/nvn/shader_seen.c): cache/shader_seen.txt in the data folder, in the shipped
// list's format. Every variant the game builds that the shipped list doesn't have is added (queued by
// shader_rec_note, written by a background thread in batches and at exit; at most 20000 records), and the next
// preparation does them after the shipped list ("[shader] prepared N + M seen before"), so a shader met once is
// ready from the second run on. NXGLUE_DEBUG_FEATURE=shader_seen=0 turns it off (nothing recorded, nothing prepared from it).
bool shader_seen_on(void);
void shader_seen_note(const ShaderRec *r);
bool shader_seen_shipped(const char *line);  // the record (its text form) is in the shipped list
// (preparation) the file's text (NULL: none) and the game id in its header (0: none)
char *shader_seen_read(uint64_t *file_game);
// (preparation) game: the id of the game files' shaders; keep (not NULL: the file was of another game): the records
// whose shaders this game has, to replace the file's records with
void shader_seen_prep_done(uint64_t game, const char *keep);
const char *shader_prep_shipped_list(void);  // the shipped list's text

// First visits: a program / pipeline / compute program the game had to build itself (preparation didn't cover it).
// what: "program", "pipeline", "compute"; a, b: its shaders' hashes; id: what it is (logged once per process)
void shader_first_visit(const char *what, uint64_t a, uint64_t b, uint64_t id);

// ---- preparation
// Shader code found in the game files for a record's hash
typedef struct ShaderBlob {
    const uint8_t *code;     // the stage's code (graphics: with the 0x30-byte NVN header and the program header)
    uint32_t size;           // bytes up to the end of its constants
    const uint8_t *control;  // its control section (NULL: not needed - the record holds the compute local size)
    uint32_t const_offset, const_size;
} ShaderBlob;

// The backend builds what a record describes: renderer_prepare* (be.h)
#include "be.h"

// The player's shader code store (shader_seen.c; file format shader_code.h): the code of every stage the game built,
// kept in cache/shader_code.bin while the background preparation is on (shader_prep_background), so the seen list's
// replay finds each record's code on any port, without reading the game's archives. note: (render thread, a first
// visit) copies the stage's code + constants into a queue the seen list's writer thread appends to the file.
bool shader_prep_background(void);  // NXGLUE_DEBUG_TEST=shader_prep=2 or NXGLUE_DEBUG_TUNE=pipeline_prewarm=assets (and not off)
bool shader_code_on(void);
void shader_code_note(uint64_t hash, const uint8_t *code, uint32_t const_offset, uint32_t const_size);
bool shader_code_has(uint64_t hash);
uint8_t *shader_code_get(uint64_t hash, ShaderBlob *b);  // a copy (free it), zero-padded past the constants; NULL: none
void shader_code_release(void);                         // (the preparation is done) the loaded file goes

// ---- the port's shipped variant list (docs/VARIANT-LISTS.md): SHADER_VARIANT_FILE in the executable's folder (the
// same rule as nxglue.profile; the port template installs it), recorded by the library's warp tour
// (tools/variant_tour.sh). Hash-only: every line is a record in its own text form (numbers only) or a "# <key>
// <value>" header line, checked at load (shader_variant_list_check) and by tools/variant_list_check.sh (the port's
// commit hook). A list that fails the check is not used. A port that ships one gets the background preparation
// (NXGLUE_DEBUG_TEST=shader_prep unset: 2) and, after the shipped records, the player's own list; a port without one: as before.
#define SHADER_VARIANT_FILE "shader_variants.txt"
#define SHADER_VARIANT_MAGIC "# gfxhost-variants 1"  // (the first line: the record format's version)
#define SHADER_VARIANT_MAX_BYTES (8l << 20)
bool shader_variant_line_ok(const char *line, size_t n);       // one line (no newline) of a list after its first
int shader_variant_list_check(const char *text, int *bad_line);  // the records, or -1 (*bad_line: the first bad one)
bool shader_prep_shipped_file(void);                             // the shipped list came from SHADER_VARIANT_FILE

// Prepares every record of the shipped list (NXGLUE_DEBUG_TRACE=shader_list=<file>: that list instead) from the game files in
// romfs (the extracted romfs folder), then the player's own list (shader_seen_*). progress(done, total) is called now
// and then: total is the number of variants this run prepares (0 while the game files are indexed), done only goes
// up and reaches total when the last build is done; *cancel (any thread) stops it early (builds already started finish in the background). Logs
// "[shader] prepared N + M seen before, not found K". Returns false
// when it couldn't start (no list, no GPU device).
bool shader_prep_run(const char *romfs, void (*progress)(int done, int total), const volatile int *cancel);
// (NXGLUE_DEBUG_TEST=shader_prep=1, tests) the same at game start, before the game's first frame: runtime/nvn/objects.c
void shader_prep_boot(const char *romfs);
// The default (NXGLUE_DEBUG_TEST=shader_prep unset = 2, every port, owner 12-11): shader_prep_boot starts it on a
// background thread (nice 19, at most two queued builds at a time), which does its work only when the prepared state
// (cache/pipelines_prepared.txt) is not complete for this GPU and driver; this stops it (cancel + join)
void shader_prep_bg_stop(void);
// The install step's status (gfxhost_prepare_run, include/gfxhost_prepare.h): done / total records, skipped (missing),
// refused (failed), the builders, the pipeline cache's size, the game file of the shader now ("" none)
typedef struct ShaderPrepStatus {
    int done, total, missing, failed, builders;
    uint64_t cache_bytes;
    const char *archive;
} ShaderPrepStatus;
// The install step (gfxhost_prepare_run with GFXHOST_PREPARE_F_INSTALL, screen.c): every builder but one core, the
// prepared state kept (resumable). status / cancelled on the calling thread. 0 done (or nothing to do), 1 stopped, -1 no device.
int shader_prep_install(const char *romfs, int builders, void (*status)(void *ctx, const ShaderPrepStatus *st),
                        int (*cancelled)(void *ctx), void *ctx, const volatile int *cancel);
// gfxhost_prepare_needed: 1 the pipelines need preparing for this GPU and driver, 0 not (or no list), -1 no device yet
int shader_prep_needed(void);

// NXGLUE_DEBUG_TUNE=pipeline_prewarm=off|seen|assets: what the background preparation prepares. seen (default): the player's own
// list, as NXGLUE_DEBUG_TEST=shader_prep=2 alone (no change); off: nothing (NXGLUE_DEBUG_TEST=shader_prep=2 does not start it); assets:
// the seen list first, then the asset list NXGLUE_DEBUG_TEST=prewarm_list=<file> (a port's install-time enumeration of the game
// files: "P <vs> <fs> <model> <prog> <state>" lines, the state in the record syntax after "c="; "U ..." lines and
// "P" lines without a state are prepared as programs only), in the background even without NXGLUE_DEBUG_TEST=shader_prep=2.
// Records of the asset list take the vertex attributes of the seen list's records with the same vertex shader.
int shader_prewarm_mode(void);  // 0 off, 1 seen, 2 assets
// One asset list line as a record line (out, the "G ..." text form); false: not a record line. *pipeline: the line
// has a sure state (a pipeline is prepared), else the program alone. attr: " a=... s=..." to insert (or NULL), flags
// the record's SR_* flags. (Exposed for the core test.)
bool shader_asset_line(const char *line, char *out, size_t n, const char *attr, uint8_t flags, bool *pipeline,
                       uint64_t *vs);

// ---- the shader caches' tag (Metal binary archive, Vulkan pipeline cache): this build, the translator, the prepared
// objects' format and the GPU / driver; a cache with another tag is discarded (rebuilt as the game runs)
#define SHADER_CACHE_VERSION 1  // (bump when what goes into the caches changes meaning)
void shader_cache_tag(char *out, size_t n, const char *gpu);       // gpu: device name, driver / OS version
bool shader_cache_tag_ok(const char *tag_path, const char *tag);   // the cache's tag file says tag
void shader_cache_tag_write(const char *tag_path, const char *tag);  // (written atomically)
bool shader_cache_write(const char *path, const void *data, size_t n);  // temp file + rename: never half-written
