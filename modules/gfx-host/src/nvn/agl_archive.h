// agl_archive.c: the AGL shader archives of a game's romfs (ShaderData/<name>.szs): Yaz0 -> SARC -> a compiled shader
// archive (.sharcb) whose program records name the stage codes the game hands NVN. Read only to name post passes
// (pass_rules.c) on the player's machine; nothing read here is ever written into this repository.
// Layout from a clean-room specification (THIRD_PARTY.md); no code from any shader tool.
// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- Yaz0 (big-endian header, then group bytes; see agl_archive.c)
size_t agl_yaz0_size(const uint8_t *d, size_t n);                           // decompressed size (0: not Yaz0)
bool agl_yaz0_decode(const uint8_t *d, size_t n, uint8_t *out, size_t outn); // false: truncated or bad back-reference

// ---- SARC (little-endian only): calls fn for each named file; returns the file count (-1: not a SARC / bad)
typedef void (*agl_file_fn)(const char *name, const uint8_t *data, size_t size, void *ctx);
int agl_sarc_each(const uint8_t *d, size_t n, agl_file_fn fn, void *ctx);

// ---- the compiled archive (.sharcb, magic BAHS): version 9 only (the only one known; others are refused)
// Reflection tables of a variation record: six (count, u64 offset) pairs. Blocks and buffers have 16-byte entries
// (u64 name offset into the string pool, i32 binding, u32 a size); the others 12 bytes (u64 name offset, then i32 binding
// / location, or for uniforms the u32 byte offset inside their block; BAHS does not say which block).
enum { AGL_BLOCKS, AGL_BUFFERS, AGL_ATTRIBS, AGL_UNIFORMS, AGL_SAMPLERS, AGL_IMAGES, AGL_NREFL };
typedef struct {
    const char *name;            // NULL: its name offset lies outside the string pool (skipped, never read past it)
    int32_t binding;             // block / buffer / sampler / image binding, attribute location (-1: unused); uniforms -1
    uint32_t value;              // block: size in bytes; buffer: the third field (element or minimum size: UNVERIFIED);
                                 // uniform: byte offset inside its block; else 0
} AglSymbol;
typedef struct {
    const char *name;            // program name (NUL-terminated inside the archive)
    uint32_t stage_mask;         // bit 0 vertex, 1 fragment, 2 geometry, 3 compute
    uint32_t first, count;       // its variation records: [first, first + count)
    uint32_t combos;             // macro combinations (count = combos x stages)
    uint32_t nmacros;
    const uint8_t *macros;       // the first macro entry (agl_macro)
    const uint8_t *macros_end;
} AglProgram;
typedef struct {
    const char *archive;         // the archive's own name (first string of its pool)
    const AglProgram *prog;
    uint32_t index;              // in the archive's variation table
    uint32_t combo;              // macro combination number inside the program
    uint32_t stage;              // the record's stage code: 0 vertex, 1 fragment, 2 geometry, 3 compute
    bool nvn_header;             // the code starts with the NVN code header (graphics stages; compute code is raw)
    uint32_t sph_type;           // (graphics) shader program header type: 1 vertex, 5 fragment, 4 geometry
    const uint8_t *code;
    uint32_t code_len;           // control +0x700 plus control +0x6FC (what gfx-host hashes); 0: unusable
    uint64_t code_hash;          // shader_code_hash (cache/shader_seen.txt); 0: unusable. For compute (stage 3) the
                                 // same rule over the raw code; that it equals a runtime hash is UNVERIFIED
    uint64_t skip_hash;          // exec.c's fragment hash (FNV-1a over 0x200 code bytes from +0x30); 0: not graphics
    const char *pool;            // the string pool (reflection names) and its size
    uint32_t pool_size;
    uint32_t nrefl[AGL_NREFL];   // entries per reflection table (agl_refl)
    const uint8_t *refl[AGL_NREFL];
} AglVariation;
typedef void (*agl_var_fn)(const AglVariation *v, void *ctx);
// walks every program's variations; returns the variation count, or a negative AGL_E* (agl_error names it). Every
// record is checked first (layout test, table bounds, stage order), so fn never sees a half-checked archive.
enum {
    AGL_EFORMAT = -1,            // not a BAHS archive, or too short
    AGL_EVERSION = -2,           // a version other than 9
    AGL_ETARGET = -3,            // header word 0x0C is not 5 (its role is UNVERIFIED; refused so no other target parses)
    AGL_EPOOL = -4,              // string pool size not a non-zero multiple of 0x1000 (0x2000 accepted: UNVERIFIED)
    AGL_ELAYOUT = -5,            // a record fails the current-layout test (the older layout is UNVERIFIED: not read)
    AGL_EBOUNDS = -6,            // a size, offset or count does not fit
    AGL_ENOMEM = -7,
};
int agl_bahs_each(const uint8_t *d, size_t n, agl_var_fn fn, void *ctx);
const char *agl_error(int rc);   // a short reason for a negative agl_bahs_each result

// entry i of reflection table t (AGL_BLOCKS..AGL_IMAGES) of a variation (false: past the table)
bool agl_refl(const AglVariation *v, int t, uint32_t i, AglSymbol *out);

// macro i of a program: name and value count (false: past the list)
bool agl_macro(const AglProgram *p, uint32_t i, const char **name, uint32_t *nvals);
// value j of macro i, j counted in the order the values are stored (NULL: none)
const char *agl_macro_value(const AglProgram *p, uint32_t i, uint32_t j);
// the value index of macro i in combination `combo`: a mixed-radix number whose first listed macro is the most
// significant digit (first_major; VERIFIED on bytes, the specification's addendum); first_major false gives the
// reverse order, kept only for tools/agl_names' order test. UINT32_MAX: bad
uint32_t agl_combo_digit(const AglProgram *p, uint32_t combo, uint32_t i, bool first_major);
// "NAME=v,NAME=v" of a combination (first listed macro major); returns the length written
size_t agl_combo_text(const AglProgram *p, uint32_t combo, char *out, size_t cap);
// does `combo` satisfy the filter "NAME=v,NAME=v" (every named macro has that value; an unknown name fails)
bool agl_combo_match(const AglProgram *p, uint32_t combo, const char *filter);

// the shared hashes
uint64_t agl_fnv(const uint8_t *d, size_t n);
