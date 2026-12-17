// tests/fake/fake.h: fake host table and fake back ends for the unit tests. SPDX-License-Identifier: MIT
//
//   FakeHost   a SyshostHost: guest memory arena (LP64 or ILP32 addresses), event table with an ordered event log,
//              fatal capture, log capture, os_write log, block_begin/end counts, transfer memory, shared memory,
//              scripted keyboard and pads (the hid split, M6)
//   FakeClock  a SyshostBackClock on virtual time: sleep_until and fake_clock_advance fire timers in deadline order
//              (ties: start order), so library "threads" written as timers run deterministically
//   FakeVfs    a SyshostBackFiles in memory: the read-only data root (base layer + mods overlay, overlay wins) and
//              save folders
//   FakeFonts  a SyshostBackFontSource: OS candidates per exact language tag ("" = the general list), an in-memory file map, a settable bundled font;
//              fake_font_sfnt() builds synthetic sfnt files (TrueType / CFF / collection) for the M1 fixtures
//   hash sink  the real one (src/back/sink.c): syshost__back_sink_hash_init
// Nothing here is game data. Every fake is per test (the harness forks per test), not thread-safe unless noted.
#ifndef SYSHOST_FAKE_H
#define SYSHOST_FAKE_H
#include <setjmp.h>
#include "syshost.h"
#include "syshost_back.h"

// ---- FakeHost
#define FAKE_MAX_EVENTS 64
#define FAKE_LOG_LINES 256
#define FAKE_EVLOG 512
typedef struct FakeEventOp { char op; uint32_t id; } FakeEventOp;   // op 'c' create, 's' signal, 'x' clear
typedef struct FakePadState { uint64_t buttons; int16_t stick[4]; uint32_t connected; } FakePadState;  // until M6's SyshostPad
typedef struct FakeHost {
    SyshostHost host;                    // host.ctx = this
    uint32_t guest_abi;
    uint8_t *arena;
    uint64_t arena_base, arena_size, arena_used;
    uint32_t nevents, event_signaled[FAKE_MAX_EVENTS + 1], event_signals[FAKE_MAX_EVENTS + 1];
    FakeEventOp evlog[FAKE_EVLOG];
    uint32_t nevlog;
    char log[FAKE_LOG_LINES][256];
    int nlog;
    int fatal_calls;
    int guest_frees;                     // guest_free calls
    char fatal_msg[512];
    jmp_buf *fatal_jmp;                  // armed by FAKE_EXPECT_FATAL; NULL = a fatal call ends the test as a FAIL
    uint64_t os_writes, os_write_bytes;
    int blocks_begun, blocks_ended;
    struct { uint32_t handle; uint64_t addr, size; } tmem[8];
    int ntmem;
    const char *keyboard_answer;         // NULL = cancelled
    int notices;
    FakePadState pads[8];
    int pad_polls;
    char last_thread_name[32];
} FakeHost;
// guest_abi SYSHOST_GUEST_LP64: arena at 0x7000000000; ILP32: at 0x10000000 (below 4 GB, as an A32 port needs)
void fake_host_init(FakeHost *f, uint32_t guest_abi, uint64_t arena_size);
void fake_host_free(FakeHost *f);
int fake_host_log_has(const FakeHost *f, const char *substr);
// create an instance on f (abi = SYSHOST_ABI); CHECKs success
SyshostInstance *fake_instance(FakeHost *f, const char *prefix);
// guest address of host pointer p in the arena (tests build requests in guest memory)
uint64_t fake_g(const FakeHost *f, const void *p);
void *fake_h(const FakeHost *f, uint64_t guest_addr);
void *fake_guest_alloc(FakeHost *f, uint64_t size, uint64_t *guest_addr);
uint32_t fake_tmem_add(FakeHost *f, uint64_t size);           // returns a handle backed by arena memory

// ---- FakeClock
#define FAKE_MAX_TIMERS 16
typedef struct FakeClock {
    SyshostBackClock clock;              // clock.ctx = this
    uint64_t now_ns;
    int64_t wall_base_s;
    struct { int used; uint64_t period, next, seq; void (*fn)(void *); void *user; char name[16]; uint64_t fires; } t[FAKE_MAX_TIMERS];
    uint64_t seq;
} FakeClock;
void fake_clock_init(FakeClock *c, uint64_t start_ns, int64_t wall_base_s);
void fake_clock_advance(FakeClock *c, uint64_t ns);          // fires every due timer, in deadline order

// ---- FakeVfs
#define FAKE_VFS_LAYER_BASE 0
#define FAKE_VFS_LAYER_MODS 1
typedef struct FakeVfsFile { uint32_t root; int layer; char path[256]; uint8_t *data; uint64_t size; } FakeVfsFile;
typedef struct FakeVfs {
    SyshostBackFiles files;              // files.ctx = this
    FakeVfsFile f[128];
    int n;
    uint64_t reads, writes;
} FakeVfs;
void fake_vfs_init(FakeVfs *v);
void fake_vfs_free(FakeVfs *v);
// adds or replaces a file (root SYSHOST_BACK_ROOT_*, layer FAKE_VFS_LAYER_* for the data root, 0 for saves)
void fake_vfs_put(FakeVfs *v, uint32_t root, int layer, const char *path, const void *data, uint64_t size);

// ---- FakeFonts
typedef struct FakeFontFile { char path[256]; uint8_t *data; uint64_t size; } FakeFontFile;
typedef struct FakeFonts {
    SyshostBackFontSource src;           // src.ctx = this
    struct { char lang[8]; SyshostBackFontCandidate c; } cand[16];
    int ncand;
    FakeFontFile file[16];
    int nfile;
    int queries, reads;
} FakeFonts;
void fake_fonts_init(FakeFonts *f);      // no OS fonts, no files; the bundled font is the library's real embedded one
void fake_fonts_set_bundled(FakeFonts *f, const void *data, uint64_t size);   // data NULL = a broken install
void fake_fonts_free(FakeFonts *f);
void fake_fonts_add_file(FakeFonts *f, const char *path, const void *data, uint64_t size);
void fake_fonts_add_system(FakeFonts *f, const char *lang, const char *path, int face);
// A synthetic sfnt: version 0x00010000 ('true' also TrueType) or 'OTTO'; the tables named (4-char tags, NULL-ended)
// each 4 bytes of zeros. With faces > 1 a 'ttcf' collection of that many identical faces. malloc'd.
uint8_t *fake_font_sfnt(uint32_t version, const char *const *tags, int faces, uint64_t *len);
#define FAKE_FONT_CMAP_LEN 88u   // the size of the "cmap" table fake_font_sfnt writes
void fake_font_fill_cmap(uint8_t *t);   // writes that cmap (ASCII, kana, CJK, Hangul)
void fake_font_strip_latin(uint8_t *p, uint64_t len);   // every cmap -> no ASCII (a kana+kanji font without Latin, DroidSansFallback-like)
void fake_font_strip_cjk(uint8_t *p, uint64_t len);   // every cmap -> ASCII only (a Latin-only fake font)

// ---- a back-end set made of fakes (any member NULL = keep the default)
void fake_back(SyshostBack *out, FakeClock *c, SyshostBackSink *sink, FakeVfs *v, FakeFonts *fonts);

#endif
