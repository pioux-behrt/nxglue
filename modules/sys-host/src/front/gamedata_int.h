// sys-host internal: the game-data plug-in loader (src/front/gamedata_plugin.c) as gamedata.c calls it.
// SPDX-License-Identifier: MIT
#pragma once
#include "syshost_gamedata.h"

typedef struct SyshostGdPlugReq {
    const char *data_root;            // the game folder (the index store lives under it)
    const char *name;                 // "<name>" of source = plugin:<name>
    const char *plugin_path;          // gamedata.src plugin = <file> (joined to the data root), NULL: search
    const char *base, *update;        // the game files (update NULL)
    const char *fingerprint;          // gamedata.src fingerprint ("" none): part of the index key
    const char *const *options;       // NULL-ended "key=value"
} SyshostGdPlugReq;

// Loads the plug-in (plugin_path, else the first of: $APPIMAGE's folder's plugins/, <exe dir>/plugins/, <exe dir>/,
// <data root>/plugins/, <data root>/../plugins/; never a system search path; options get data_root= first), checks
// its table, opens the game files and its program image: an image reader over it (not DIRECT: the block cache sits
// in front). NULL, why set, on any failure.
SyshostImageReader *syshost_gdplug_reader(const SyshostGdPlugReq *q, char *why, size_t why_size);

// The code files (syshost_gamedata_exefs): loads and opens as above (no image), then makes exefs_dir hold exactly
// the plug-in's code files. 1 written, 0 already the same (main's build id and every file's size), -1 error (why).
int syshost_gdplug_code_sync(const SyshostGdPlugReq *q, const char *exefs_dir, char *why, size_t why_size);

// The index store (CONTRACTS 4.15): <data root>/.gamedata-index/<name>.idx. key = every input that decides the
// index bytes. Exposed for the tests.
#define SYSHOST_GDIDX_DIR ".gamedata-index"
int syshost_gdidx_load(const char *data_root, const char *name, const char *key, uint32_t format, void **data,
                       uint64_t *size);
int syshost_gdidx_save(const char *data_root, const char *name, const char *key, uint32_t format, const void *data,
                       uint64_t size);

// ---- setup: game files (setup_pkg.c). A loaded plug-in, by file (name from its table).
typedef struct SyshostGdPlug SyshostGdPlug;
// the installed plug-ins (the search folders above, first of each name): count
int syshost_gdplug_list(const char *data_root, char names[][33], char paths[][2400], int cap);
SyshostGdPlug *syshost_gdplug_load(const char *path, char *why, size_t why_size);
const char *syshost_gdplug_name(const SyshostGdPlug *g);
void syshost_gdplug_free(SyshostGdPlug *g);
typedef struct SyshostGdProbe {
    uint32_t kind, version;           // NXGD_KIND_*; the version number (ABI 1.1 plug-ins)
    uint64_t title_id;
    char display_version[32];
    char need_option[32], need_label[64];   // probe -1 because a file is missing (ABI 1.1): which [options] key
} SyshostGdProbe;
// 1 the plug-in reads file, 0 not, -1 it does but can't use it (why; need_* set when a file is missing)
int syshost_gdplug_probe(SyshostGdPlug *g, const char *data_root, const char *file, SyshostGdProbe *out, char *why,
                         size_t why_size);
typedef struct SyshostGdVariant {
    uint32_t kind, version;
    uint64_t title_id;
    uint8_t build_id[32];
    int has_build_id;
    char display_version[32];
    int update;                       // index into the updates given, -1 none
    char options[4][1100];            // "key=value" for gamedata.src [options]
    int n_options;
} SyshostGdVariant;
// the plug-in's variants (newest first): count, -1 error (why), -2 a 1.0 plug-in (no list: open the file as it is)
int syshost_gdplug_variants(SyshostGdPlug *g, const char *data_root, const char *base, const char *const *updates,
                            SyshostGdVariant *out, int cap, char *why, size_t why_size);
