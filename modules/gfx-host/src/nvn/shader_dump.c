// Opt-in runtime capture of the shaders a game hands to NVN (NXGLUE_DEBUG_TRACE=dump_shaders=<folder>, off by default): each stage
// of each nvnProgramSetShaders(Ext) call is written once to <folder>/<hash>.<stage>.nvsh, one file per stage, for
// testing the translator over the shaders a game really uses. <hash> is shader_code_hash over the code blob up to the end of
// its constants (the name the runtime's logs and shader records give the stage), so files are also deduplicated
// across runs.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvn.h"
#include "shader_prep.h"

static const char *dump_dir;
static pthread_once_t dump_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t dump_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t dump_seen[1 << 16];  // (hash ^ stage) | 1, linear probing; when full, the file check alone

static void dump_init(void) {
    const char *d = gfxhost__getenv("NXGLUE_DEBUG_TRACE:dump_shaders");
    if (!d || !*d) return;
    mkdir(d, 0777);
    dump_dir = d;
    LOG("[shader] dumping each program stage to %s\n", d);
}

static bool dump_first(uint64_t key) {  // (under dump_lock)
    key |= 1;
    for (size_t i = key & 0xFFFF, n = 0; n < 0x10000; i = (i + 1) & 0xFFFF, n++) {
        if (dump_seen[i] == key) return false;
        if (!dump_seen[i]) { dump_seen[i] = key; return true; }
    }
    return true;
}

void gfxhost__shader_dump_stage(const NvnShaderStage *s) {
    pthread_once(&dump_once, dump_init);
    if (!dump_dir || !s->code_addr || !s->const_offset || s->stage > 5) return;
    static const char *const ext[6] = {"vs", "fs", "gs", "tcs", "tes", "cs"};
    const uint8_t *code = (const uint8_t *)(uintptr_t)s->code_addr;
    uint32_t len = s->const_offset + s->const_size;
    uint64_t h = shader_code_hash(code, len);
    pthread_mutex_lock(&dump_lock);
    bool first = dump_first(h ^ s->stage);
    pthread_mutex_unlock(&dump_lock);
    if (!first) return;
    char path[1024], tmp[1100];
    snprintf(path, sizeof path, "%s/%016llx.%s.nvsh", dump_dir, (unsigned long long)h, ext[s->stage]);
    if (access(path, F_OK) == 0) return;
    static int serial;
    snprintf(tmp, sizeof tmp, "%s.tmp.%d.%d", path, (int)getpid(), __atomic_fetch_add(&serial, 1, __ATOMIC_RELAXED));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    uint32_t hdr[8] = {0x4853564E /* "NVSH" */, 1, s->stage, s->const_offset, s->const_size, 3 /* runtime */};
    memcpy(&hdr[6], &h, 8);
    bool ok = write(fd, hdr, sizeof hdr) == (ssize_t)sizeof hdr && write(fd, code, len) == (ssize_t)len;
    close(fd);
    if (ok && link(tmp, path) != 0 && errno != EEXIST) ok = false;  // (link: a racing writer keeps its file)
    unlink(tmp);
    if (!ok) LOG("[shader] dump of %s failed\n", path);
}
