// examples/gamedata_plugin/xmp_pack.c: writes an "example stream" (see nxgd_example.c) from a plain RomFS image, for
// the plug-in tests and benches; --evict drops a file from the page cache (posix_fadvise) before a cold-open bench.
//   xmp_pack <plain image> <out> [chunk KiB, default 64]      xmp_pack --evict <file>...
// Test fixture only: the stream is a made-up format, not a game format.
// SPDX-License-Identifier: MIT
#define _FILE_OFFSET_BITS 64
#define _DEFAULT_SOURCE 1
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv) {
    if (argc >= 3 && !strcmp(argv[1], "--evict")) {
        int rc = 0;
        for (int i = 2; i < argc; i++) {
            int fd = open(argv[i], O_RDONLY);
            if (fd < 0 || fdatasync(fd) != 0 || posix_fadvise(fd, 0, 0, POSIX_FADV_DONTNEED) != 0) { perror(argv[i]); rc = 1; }
            if (fd >= 0) close(fd);
        }
        return rc;
    }
    if (argc < 3) { fprintf(stderr, "usage: xmp_pack <plain image> <out> [chunk KiB] | --evict <file>...\n"); return 2; }
    uint32_t chunk = (argc > 3 ? (uint32_t)atoi(argv[3]) : 64u) << 10;
    FILE *in = fopen(argv[1], "rb"), *out = fopen(argv[2], "wb");
    if (!in || !out || !chunk) { perror("open"); return 1; }
    fseeko(in, 0, SEEK_END);
    uint64_t isize = (uint64_t)ftello(in), zero = 0, stored = 0;
    fseeko(in, 0, SEEK_SET);
    uint8_t hdr[32] = "NXGDXMP1";
    memcpy(hdr + 8, &isize, 8), memcpy(hdr + 16, &chunk, 4);
    uint8_t *buf = malloc(chunk);
    if (!buf || fwrite(hdr, 1, 32, out) != 32) return 1;
    for (uint64_t off = 0; off < isize;) {
        uint32_t len = isize - off < chunk ? (uint32_t)(isize - off) : chunk;
        if (fread(buf, 1, len, in) != len) { perror("read"); return 1; }
        uint32_t z = 0;
        while (z < len && !buf[z]) z++;
        uint32_t rec[2] = {len, z == len};
        if (fwrite(rec, 4, 2, out) != 2 || (z != len && fwrite(buf, 1, len, out) != len)) { perror("write"); return 1; }
        if (z == len) zero++; else stored++;
        off += len;
    }
    if (fclose(out)) { perror("close"); return 1; }
    fclose(in);
    printf("xmp_pack: %llu bytes, %llu stored + %llu zero chunks of %u KiB\n", (unsigned long long)isize,
           (unsigned long long)stored, (unsigned long long)zero, chunk >> 10);
    return 0;
}
