// tools/sust_census.c: which compute shaders of a shader dump store to storage images (SUST.B), and the shape of their
// store coordinates (no GPU, no game data in the tree): one row per storing shader with the runtime cs hash (0x200 bytes
// after the 0x30 prefix, as exec.c), image count, stores, texel fetches (rsc), shared memory, barriers, atomics, and
// whether the store coordinates look like gl_GlobalInvocationID. -g <cshash> prints that shader's GLSL.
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
static int count(const char *s, const char *pat) {
    int n = 0;
    for (const char *p = s; (p = strstr(p, pat)); p += strlen(pat)) n++;
    return n;
}

int main(int argc, char **argv) {
    const char *dir = NULL; uint64_t want = 0; int all = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-g") && i + 1 < argc) want = strtoull(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "-a")) all = 1;
        else dir = argv[i];
    }
    if (!dir) { fprintf(stderr, "usage: sust_census [-a] [-g cshash] <nvsh dir>\n"); return 2; }
    DIR *d = opendir(dir);
    if (!d) { perror(dir); return 2; }
    struct dirent *e;
    unsigned ncs = 0, nst = 0, nfail = 0;
    while ((e = readdir(d))) {
        size_t l = strlen(e->d_name);
        if (l < 8 || strcmp(e->d_name + l - 8, ".cs.nvsh")) continue;
        char path[4096];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        FILE *f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t *buf = calloc(1, (size_t)n + 0x1000);
        if (fread(buf, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(buf); continue; }
        fclose(f);
        if (n < 32 + 0x230) { free(buf); continue; }
        const uint8_t *code = buf + 32;
        size_t clen = (size_t)n - 32;
        uint64_t h = hmix(1469598103934665603ull, code + 0x30, 0x200);
        ncs++;
        ShaderKey k; memset(&k, 0, sizeof k); k.glsl = true;
        ShaderInfo *si = maxwell_translate(code, clen, STAGE_COMPUTE, &k);
        if (!si || !si->msl) { nfail++; if (si) maxwell_free(si); free(buf); continue; }
        const char *g = si->msl;
        int ndirect = 0;
        for (int i = 0; i < si->nimg; i++) ndirect += si->img[i].scaled ? 1 : 0;
        if (si->nimg || all) {
            if (si->nimg) nst++;
            if (!want)
                printf("%.16s\tcs %016llx\timg %d\tstores %d\tfetch_rsc %d\ttexsize %d\tshared %d\tbarrier %d\tatomic %d\tgid %d\tlid %d\twgid %d\tdirect %d/%d\n",
                       e->d_name, (unsigned long long)h, si->nimg, count(g, "imageStore("), count(g, "rsc("),
                       count(g, "tsize"), count(g, "shared "), count(g, "barrier()"), count(g, "atomic"),
                       count(g, "gl_GlobalInvocationID"), count(g, "gl_LocalInvocationID"), count(g, "gl_WorkGroupID"), ndirect, si->nimg);
        }
        if (want && h == want) printf("// %s cs %016llx\n%s\n", e->d_name, (unsigned long long)h, g);
        maxwell_free(si);
        free(buf);
    }
    closedir(d);
    if (!want) printf("# cs %u, storing %u, translate failures %u\n", ncs, nst, nfail);
    return 0;
}
