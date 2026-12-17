// tools/romfscheck.c: a player's romfs/ folder as the virtual image (include/syshost_romfs.h).
// romfscheck <romfs folder> [--fds N] [--read] [--bench] [--mods <mods folder> [--state <mods-state.ini>] [--title <hex>]]
//            [--image <RomFS image file> | --root <game folder>] [--hash] [--write <file>] [--cache-mb N] [--layout nx|ctr]
// --layout ctr: serve the 3DS level-3 layout (syshost_romfs.h version 5); an --image may be a 3DS RomFS (IVFC or level 3).
//            [--nup <file> [--index <file> | --no-index] [--streams N] [--info] [--write-index <file|-> [--interval MB]]
//             [--extract exefs|romfs|data <folder>]]
// --nup: the romfs of a NUP package (syshost_nup.h) as the base source; --info: its packages and codecs;
// --write-index: our seek index for it ('-': the game folder's index folder with --root, else beside the NUP),
// --interval MiB between checkpoints (default 16);
// --rand-reads N: random 64 KB reads per --bench pass (default 20000; the same offsets each pass); --rand-span MB:
// only in the first MB of the image; --cache-mb N|off: the image block cache or the NUP decoded-file cache
// (--cache-file-mb: its largest file); --drop-between: the page cache dropped between the two --bench passes (root); --extract: one of its trees (update over base) into a folder.
// --image: the image file as the base source instead of a folder; --root: the source syshost_gamedata_open picks for
// a game folder (gamedata.src, else romfs/); --hash: FNV-1a 64 of the whole image view; --write: the image view to a
// file (zero runs skipped: sparse). syshost_gamedata.h, game-data sources M1. --override <x> (with --root): the port's
// NXGLUE_GAMEDATA value ("folder", an image or a description file, e.g. one naming a plug-in, M3). The open time is
// printed ("open: N ms"), and --bench adds random 4 KiB reads (the block-cache path of a plug-in source).
// Prints the layout line; --mods: the folder's mods scanned (syshost_mods.h, tier full) and layered over it, with the
// mods line, each mod's status and the conflict report; --read: every byte of the virtual image read once (16 MB chunks; a file that can't be read
// = exit 1); --bench: read throughput, sequential (4 MB reads) and random (64 KB reads), twice.
// Runs on the user's own files, locally; nothing it reads is kept.
// SPDX-License-Identifier: MIT
#define _GNU_SOURCE 1
#include "syshost_gamedata.h"
#include "syshost_mods.h"
#include "syshost_nup.h"
#include "syshost_romfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
static uint64_t rng = 0x2545F4914F6CDD1Dull;
static uint64_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

static double seq(SyshostRomfs *r, uint64_t size, uint8_t *buf, uint64_t limit) {
    double t = now();
    uint64_t done = 0;
    for (uint64_t off = 0; off < size && done < limit; off += 4u << 20) done += (uint64_t)syshost_romfs_read(r, buf, 4u << 20, off);
    return done / (now() - t) / 1e6;
}
static double rand_rd(SyshostRomfs *r, uint64_t size, uint8_t *buf, int n, uint64_t len) {
    uint64_t save = rng;
    double t = now();
    for (int i = 0; i < n; i++) syshost_romfs_read(r, buf, len, rnd() % size);
    rng = save;
    return n / (now() - t);
}

static void nup_line(const SyshostRomfsSource *src, const char *what) {
    SyshostNupStats n = {.size = sizeof n};
    if (!src || syshost_nup_source_stats(src, &n)) return;
    printf("nup %s: zstd reads %llu (ring %llu, starts %llu, restores %llu), decoded %llu MB; file cache %llu/%llu MB "
           "(files <= %llu KB, %llu held, peak %llu MB): hits %llu, misses %llu, fills %llu, extends %llu (%llu MB), evictions %llu, "
           "no room %llu, waits %llu, failed %llu\n", what,
           (unsigned long long)n.zstd_reads, (unsigned long long)n.ring_hits, (unsigned long long)n.starts,
           (unsigned long long)n.restores, (unsigned long long)(n.decoded_bytes >> 20), (unsigned long long)(n.cache_bytes >> 20),
           (unsigned long long)(n.cache_bytes_max >> 20), (unsigned long long)(n.cache_file_max >> 10),
           (unsigned long long)n.cache_files, (unsigned long long)(n.cache_peak_bytes >> 20), (unsigned long long)n.cache_hits,
           (unsigned long long)n.cache_misses, (unsigned long long)n.cache_fills, (unsigned long long)n.cache_extends, (unsigned long long)(n.cache_fill_bytes >> 20),
           (unsigned long long)n.cache_evictions, (unsigned long long)n.cache_nofit, (unsigned long long)n.cache_waits,
           (unsigned long long)n.cache_fill_fail);
}

int main(int argc, char **argv) {
    const char *folder = NULL;
    int bench = 0, readall = 0, drop = 0;
    unsigned fds = 0;
    const char *mods_dir = NULL, *state = NULL;
    unsigned long long title = 0;
    const char *image = NULL, *root = NULL, *write_to = NULL, *override = NULL;
    int hash = 0;
    unsigned cache_mb = 0, cache_file_mb = 0;
    unsigned long long rand_span = 0;
    const char *nup = NULL, *index = NULL, *write_index = NULL, *ex_tree = NULL, *ex_dest = NULL;
    unsigned streams = 0, interval = 16;
    int info = 0, nrand = 20000;
    unsigned layout = SYSHOST_ROMFS_LAYOUT_NX;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--fds") && i + 1 < argc) fds = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--layout") && i + 1 < argc) layout = !strcmp(argv[++i], "ctr") ? SYSHOST_ROMFS_LAYOUT_CTR : SYSHOST_ROMFS_LAYOUT_NX;
        else if (!strcmp(argv[i], "--mods") && i + 1 < argc) mods_dir = argv[++i];
        else if (!strcmp(argv[i], "--state") && i + 1 < argc) state = argv[++i];
        else if (!strcmp(argv[i], "--title") && i + 1 < argc) title = strtoull(argv[++i], NULL, 16);
        else if (!strcmp(argv[i], "--bench")) bench = 1;
        else if (!strcmp(argv[i], "--drop-between")) drop = 1;
        else if (!strcmp(argv[i], "--read")) readall = 1;
        else if (!strcmp(argv[i], "--hash")) hash = 1;
        else if (!strcmp(argv[i], "--image") && i + 1 < argc) image = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--override") && i + 1 < argc) override = argv[++i];
        else if (!strcmp(argv[i], "--write") && i + 1 < argc) write_to = argv[++i];
        else if (!strcmp(argv[i], "--cache-mb") && i + 1 < argc) i++, cache_mb = !strcmp(argv[i], "off") ? 0xFFFFFFFFu : (unsigned)atoi(argv[i]);
        else if (!strcmp(argv[i], "--cache-file-mb") && i + 1 < argc) cache_file_mb = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--rand-span") && i + 1 < argc) rand_span = strtoull(argv[++i], NULL, 10) << 20;
        else if (!strcmp(argv[i], "--nup") && i + 1 < argc) nup = argv[++i];
        else if (!strcmp(argv[i], "--index") && i + 1 < argc) index = argv[++i];
        else if (!strcmp(argv[i], "--no-index")) index = "";
        else if (!strcmp(argv[i], "--streams") && i + 1 < argc) streams = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--info")) info = 1;
        else if (!strcmp(argv[i], "--rand-reads") && i + 1 < argc) nrand = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--write-index") && i + 1 < argc) write_index = argv[++i];
        else if (!strcmp(argv[i], "--interval") && i + 1 < argc) interval = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "--extract") && i + 2 < argc) ex_tree = argv[++i], ex_dest = argv[++i];
        else if (!folder) folder = argv[i];
    }
    char why0[600];
    if (nup && info) {
        SyshostNupInfo in = {.size = sizeof in};
        if (syshost_nup_info(nup, &in, why0, sizeof why0)) { fprintf(stderr, "nup: %s\n", why0); return 1; }
        printf("nup: title %016llx \"%s\" %s, base v%u, update v%u (%u updates, %u add-ons, %u packages)\n",
               (unsigned long long)in.title_id, in.name, in.display_version, in.base_version, in.update_version, in.updates,
               in.addons, in.packages);
        printf("nup romfs: %llu files; raw %llu (%llu MB); zstd %llu (%llu MB -> %llu MB stored), over 4/16/64 MiB: %llu/%llu/%llu, "
               "largest %llu MB\n", (unsigned long long)in.files, (unsigned long long)in.raw_files,
               (unsigned long long)(in.raw_bytes >> 20), (unsigned long long)in.zstd_files, (unsigned long long)(in.zstd_bytes >> 20),
               (unsigned long long)(in.zstd_stored >> 20), (unsigned long long)in.zstd_over[0], (unsigned long long)in.zstd_over[1],
               (unsigned long long)in.zstd_over[2], (unsigned long long)(in.zstd_max >> 20));
    }
    if (nup && write_index) {
        SyshostNupIndexStats st = {.size = sizeof st};
        char ip[2304];
        if (!strcmp(write_index, "-") && root && syshost_nup_index_path(nup, root, ip, sizeof ip) == 0) write_index = ip;
        if (syshost_nup_index_write(nup, strcmp(write_index, "-") ? write_index : NULL, interval, &st, why0, sizeof why0)) {
            fprintf(stderr, "index: %s\n", why0);
            return 1;
        }
        printf("index: every %u MiB: %u files, %llu checkpoints, %llu KB, decoded %llu MB in %.1f s, window max %u KB\n", interval,
               st.files, (unsigned long long)st.checkpoints, (unsigned long long)(st.index_bytes >> 10),
               (unsigned long long)(st.decoded_bytes >> 20), st.us / 1e6, st.window_max >> 10);
    }
    if (nup && ex_tree) {
        if (syshost_nup_extract(nup, ex_tree, ex_dest, why0, sizeof why0)) { fprintf(stderr, "extract: %s\n", why0); return 1; }
        printf("extract: %s -> %s\n", ex_tree, ex_dest);
    }
    if (nup && (info || write_index || ex_tree) && !bench && !readall && !hash && !write_to) return 0;
    if (!folder && !image && !root && !nup) {
        fprintf(stderr, "usage: romfscheck <romfs folder> | --image <file> | --root <game folder> [--fds N] [--read] [--bench] [--hash] "
                        "[--write <file>] [--cache-mb N] [--mods <dir> [--state <file>] [--title <hex>]]\n");
        return 2;
    }
    char why[512], line[1024];
    SyshostRomfsOpen o = {sizeof o, fds, folder, NULL, 0, layout, NULL};
    SyshostMods *mods = NULL;
    if (mods_dir) {
        SyshostModsScan ms = {.size = sizeof ms, .tier = SYSHOST_MODS_FULL, .dir = mods_dir, .state_file = state,
                              .title_id = title, .api = 1};
        mods = syshost_mods_scan(&ms, why, sizeof why);
        if (!mods) { fprintf(stderr, "mods: %s\n", why); return 1; }
        syshost_mods_describe(mods, line, sizeof line);
        printf("%s\n", line);
        for (uint32_t i = 0; i < syshost_mods_count(mods); i++) {
            SyshostMod d = {.size = sizeof d};
            syshost_mods_get(mods, i, &d);
            printf("  %u %s %s%s%s (%u files, %u aliases)\n", i, d.id, syshost_mods_status_name(d.status), d.why[0] ? ": " : "",
                   d.why, d.files, d.n_aliases);
        }
        syshost_mods_layers(mods, &o.layers, &o.n_layers);
    }
    SyshostRomfs *r = NULL;
    SyshostRomfsSource *nupsrc = NULL;
    char note[700] = "";
    double t_open = now();
    if (root) {
        SyshostGamedataOpen g = {sizeof g, fds, root, o.layers, o.n_layers, SYSHOST_GAMEDATA_AUTO, cache_mb, layout, override, note, sizeof note};
        r = syshost_gamedata_open(&g, why, sizeof why);
    } else if (nup) {
        SyshostNupSourceOpen no = {sizeof no, streams, cache_mb, cache_file_mb, index};
        SyshostRomfsSource *src = nupsrc = syshost_nup_source_open(nup, &no, why, sizeof why);
        o.folder = NULL, o.source = src;
        r = src ? syshost_romfs_open(&o, why, sizeof why) : NULL;
    } else if (image) {
        SyshostImageReader *rd = syshost_gamedata_open_file(image, why, sizeof why);
        SyshostRomfsSource *src = rd ? syshost_gamedata_image_source(rd, cache_mb, why, sizeof why) : NULL;
        o.folder = NULL, o.source = src;
        r = src ? syshost_romfs_open(&o, why, sizeof why) : NULL;
    } else {
        r = syshost_romfs_open(&o, why, sizeof why);
    }
    if (note[0]) printf("%s\n", note);
    if (!r) { fprintf(stderr, "open: %s\n", why); return 1; }
    printf("open: %.1f ms\n", (now() - t_open) * 1e3);
    syshost_romfs_describe(r, line, sizeof line);
    printf("%s\n", line);
    const SyshostRomfsConflict *rows;
    uint32_t nc = syshost_romfs_conflicts(r, &rows);
    for (uint32_t i = 0; i < nc; i++)
        printf("  conflict %s: %s wins over %u\n", rows[i].path, syshost_romfs_layer_name(r, rows[i].winner), rows[i].n_losers);
    uint64_t size = syshost_romfs_size(r);
    printf("virtual image %llu bytes\n", (unsigned long long)size);
    int rc = 0;
    uint8_t *a = malloc(16u << 20);
    if (!a) return 1;
    if (readall) {
        double t = now();
        for (uint64_t off = 0; off < size; off += 16u << 20) {
            uint64_t n = size - off < (16u << 20) ? size - off : (16u << 20);
            if (syshost_romfs_read(r, a, n, off) != (int64_t)n) { printf("READ FAIL at %llu\n", (unsigned long long)off); rc = 1; break; }
        }
        if (!rc) printf("read: %llu bytes in %.1f s\n", (unsigned long long)size, now() - t);
    }
    if (hash || write_to) {
        FILE *w = write_to ? fopen(write_to, "wb") : NULL;
        if (write_to && !w) { fprintf(stderr, "can't write %s\n", write_to); return 1; }
        uint64_t h = 0xCBF29CE484222325ull;
        for (uint64_t off = 0; off < size && !rc; off += 16u << 20) {
            uint64_t n = size - off < (16u << 20) ? size - off : (16u << 20);
            if (syshost_romfs_read(r, a, n, off) != (int64_t)n) { printf("READ FAIL at %llu\n", (unsigned long long)off); rc = 1; break; }
            if (hash) for (uint64_t i = 0; i < n; i++) h = (h ^ a[i]) * 0x100000001B3ull;
            if (w) {
                uint64_t z = 0;
                while (z < n && !a[z]) z++;
                if (z < n) { if (fseeko(w, (off_t)off, SEEK_SET) || fwrite(a, 1, n, w) != n) rc = 1; }
            }
        }
        if (w) {
            if (!rc && (fflush(w) || ftruncate(fileno(w), (off_t)size))) rc = 1;
            if (fclose(w)) rc = 1;
            if (rc) fprintf(stderr, "write %s failed\n", write_to);
        }
        if (hash && !rc) printf("image hash %016llx\n", (unsigned long long)h);
    }
    if (bench) {
        uint64_t span = rand_span && rand_span < size ? rand_span : size;   // --rand-span: random reads in the first MB only
        for (int pass = 0; pass < 2; pass++) {
            printf("seq MB/s (first 2 GB): %.0f | random 64K reads/s: %.0f%s | random 4K reads/s: %.0f\n", seq(r, size, a, 2ull << 30),
                   rand_rd(r, span, a, nrand, 65536), span < size ? " (span)" : "", rand_rd(r, span, a, nrand, 4096));
            char what[16];
            snprintf(what, sizeof what, "pass %d", pass + 1);
            nup_line(nupsrc, what);
            if (drop && !pass)   // --drop-between: page cache dropped before pass 2 (root; the in-process caches stay)
                printf("drop page cache: %s\n", system("sync; echo 3 > /proc/sys/vm/drop_caches") == 0 ? "ok" : "FAILED");
        }
    }
    SyshostRomfsStats s = {.size = sizeof s};
    syshost_romfs_stats(r, &s);
    printf("stats: reads %llu, opens %llu, peak fds %u/%u\n", (unsigned long long)s.reads, (unsigned long long)s.opens, s.peak_fds, s.max_fds);
    if (s.src_kind)
        printf("source: reads %llu, %llu MB, %llu ms; cache %u x %llu KB: hits %llu, misses %llu, bypass %llu MB, fill %llu MB\n",
               (unsigned long long)s.src_reads, (unsigned long long)(s.src_read_bytes >> 20), (unsigned long long)(s.src_read_us / 1000),
               s.cache_blocks, (unsigned long long)(s.cache_block_bytes >> 10), (unsigned long long)s.cache_hits,
               (unsigned long long)s.cache_misses, (unsigned long long)(s.cache_bypass_bytes >> 20), (unsigned long long)(s.cache_fill_bytes >> 20));
    free(a);
    syshost_romfs_close(r);
    syshost_mods_free(mods);
    return rc;
}
