// tools/fsdepth_census.c: which fragment shaders of a shader dump write depth, and what (no GPU, no game data in the
// tree). Reads <dir>/*.fs.nvsh (NXGLUE_DEBUG_TRACE=dump_shaders or the shader_extract corpus), translates each to GLSL and prints
// one row per depth-writing stage: the corpus hash, the runtime's fs hash (exec.c: 0x200 bytes after the 0x30 prefix)
// and the depth class the translator gave it. -g <fshash> prints that stage's GLSL.
// SPDX-License-Identifier: MIT
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shader.h"

static uint64_t hmix(uint64_t h, const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001B3ull; }
    return h;
}

int main(int argc, char **argv) {
    const char *dir = NULL; uint64_t want = 0; int all = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-g") && i + 1 < argc) want = strtoull(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "-a")) all = 1;
        else dir = argv[i];
    }
    if (!dir) { fprintf(stderr, "usage: fsdepth_census [-a] [-g fshash] <nvsh dir>\n"); return 2; }
    DIR *d = opendir(dir);
    if (!d) { perror(dir); return 2; }
    struct dirent *e;
    unsigned nfs = 0, ndepth = 0, nclass[8] = {0};
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 8 || strcmp(e->d_name + l - 8, ".fs.nvsh")) continue;
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t *buf = malloc((size_t)n + 0x1000);
        memset(buf, 0, (size_t)n + 0x1000);
        if (fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); continue; }
        fclose(f);
        if (n < 32 + 0x230) { free(buf); continue; }
        const uint8_t *code = buf + 32;
        size_t clen = (size_t)n - 32;
        uint64_t fh = hmix(1469598103934665603ull, code + 0x30, 0x200);
        nfs++;
        ShaderKey k; memset(&k, 0, sizeof k); k.glsl = true;
        ShaderInfo *si = maxwell_translate(code, clen, STAGE_FRAGMENT, &k);
        if (!si) { free(buf); continue; }
        if (si->depth_class || all) {
            if (si->depth_class) ndepth++;
            nclass[si->depth_class & 7]++;
            if (!want) printf("%.16s\tfs %016llx\twrites_depth %d\tclass %d\tdiscard %d\tother %016llx\n", e->d_name, (unsigned long long)fh,
                              si->writes_depth, si->depth_class, si->uses_discard, (unsigned long long)si->depth_other);
        }
        if (want && fh == want) printf("// %s fs %016llx class %d\n%s\n", e->d_name, (unsigned long long)fh, si->depth_class, si->msl);
        maxwell_free(si);
        free(buf);
    }
    closedir(d);
    if (!want) printf("# fs %u, depth outputs %u: gl_FragCoord.z (class 1) %u, other (class 2) %u\n", nfs, ndepth, nclass[1], nclass[2]);
    return 0;
}
