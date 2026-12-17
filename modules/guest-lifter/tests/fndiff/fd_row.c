// tests/fndiff/fd_row.c: the library-row arm of the per-function differential harness (research diffharness-20261201).
// Runs the -host library's SDK rows on the same typed inputs as the lifted and native arms (fndiff.h) and prints
// the same "F" lines (ret, heap, chg; the guest-only fields are "-"). Linked with the row sources it tests (today
// sys-host src/sdk/util.c, os.c, image_jpeg.c + image_jmem.c + the vendored libjpeg; audio-host src/sdk/codec.c).
// The os rows run over fd_osk.h's model kernel (the SyshostSync below), the same one the guest arms' SVCs reach.
// Each case runs under a 300 ms CPU timer (outcome timeout); a row abort is outcome abrt, a model block blk.
// SPDX-License-Identifier: MIT
//
//   fd_row <resolved spec> <cases> <seed>
// FD_PLANT=<name>: the self-test plant: that row is called with its second argument one smaller (must be caught): the
// first length of a buffer call, the output pointer of a jdec call (rows written one byte low); a call with neither
// gets its first argument (the object) 4 bytes off.
//   fd_row --variant <sdk build id> <resolved spec>   lists the spec's functions whose L2 row has no layout variant for
//                                                    that build (the row never binds there)
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>
#include "fndiff.h"
#include "nx_sdk_row.h"
#include "syshost_sdk.h"

const NxSdkRow *syshost__sdk_util_rows(uint32_t *count);
const NxSdkRow *syshost__sdk_os_rows(uint32_t *count);
const NxSdkRow *syshost__sdk_image_rows(uint32_t *count);
const NxSdkRow *audiohost_sdk_table(uint32_t *count);

static sigjmp_buf fd_jb;
static volatile int fd_jb_on;
static const char *const OUT[] = {"ok", "segv", "bus", "ill", "fpe", "timeout", "brk", "udf", "abrt", "depth", "blk"};
// a row's SDK abort (sys-host table.c in the library): outcome abrt for the case (the SDK's own abort: svcBreak)
void syshost__sdk_fatal(const NxSdkEnv *env, const char *msg) __attribute__((noreturn));
void syshost__sdk_fatal(const NxSdkEnv *env, const char *msg) {
    (void)env;
    if (fd_jb_on) siglongjmp(fd_jb, 8);
    fprintf(stderr, "fd_row: row abort in %s: %s\n", fd_cur ? fd_cur->name : "?", msg);
    exit(3);
}
static void on_signal(int sig) {
    if (!fd_jb_on) _exit(4);
    siglongjmp(fd_jb, sig == SIGSEGV ? 1 : sig == SIGBUS ? 2 : sig == SIGILL ? 3 : sig == SIGFPE ? 4 : sig == SIGVTALRM ? 5 : 8);
}

// The rows' kernel: fd_osk.h's model, as harness.c rt_svc hands it the guest arms' SVCs.
static void blocked(int r) { if (r == FDK_BLOCK) siglongjmp(fd_jb, 10); }
static uint32_t k_handle(void *ctx) { (void)ctx; return fd_k.self; }
static int k_arb_lock(void *ctx, uint64_t a, uint32_t owner, uint32_t self) { (void)ctx; int r = fdk_arb_lock(a, owner, self); blocked(r); return r; }
static int k_arb_unlock(void *ctx, uint64_t a) { (void)ctx; return fdk_arb_unlock(a); }
static int k_wait_key(void *ctx, uint64_t a, uint64_t key, uint32_t self, int64_t ns) { (void)ctx; int r = fdk_wait_key(a, key, self, ns); blocked(r); return r; }
static int k_signal_key(void *ctx, uint64_t key, int32_t n) { (void)ctx; return fdk_signal_key(key, n); }
static int k_wait_addr(void *ctx, uint64_t a, uint32_t t, int32_t v, int64_t ns) { (void)ctx; int r = fdk_wait_addr(a, t, v, ns); blocked(r); return r; }
static int k_signal_addr(void *ctx, uint64_t a, uint32_t t, int32_t v, int32_t n) { (void)ctx; return fdk_signal_addr(a, t, v, n); }
static int k_wait_sync(void *ctx, const uint32_t *h, int32_t n, int64_t ns, int32_t *idx) { (void)ctx, (void)h; int r = fdk_wait_sync(n, ns, idx); blocked(r); return r; }
static void k_sleep(void *ctx, int64_t ns) { (void)ctx, (void)ns; }
static uint64_t k_ticks(void *ctx) { (void)ctx; return fdk_ticks(); }
static uint64_t k_tls(void *ctx) { (void)ctx; return FD_TLS; }
static const SyshostSync fd_sync = {sizeof(SyshostSync), 0, k_handle, k_arb_lock, k_arb_unlock, k_wait_key, k_signal_key,
                                    k_wait_addr, k_signal_addr, k_wait_sync, k_sleep, k_ticks, k_tls};
const SyshostSync *syshost__sdk_sync(const NxSdkEnv *env) { (void)env; return &fd_sync; }

// audio-host's host Opus decoder (src/core/codec_opus.c) is not linked: the codec spec covers the rows that never
// reach it (GetOpusPacketSize, the getters, Reset, Finalize of a decoder the row never made). A row that does reach
// it is a harness gap and stops the run loudly, never a pass.
#define OPUS_GAP(f) fprintf(stderr, "fd_row: %s reached in %s: link the host Opus decoder first\n", f, fd_cur ? fd_cur->name : "?"), exit(5)
void *audiohost_core_opus_create(uint32_t a, uint32_t b, uint32_t c, uint32_t d, const uint8_t *e, int *f) { (void)a, (void)b, (void)c, (void)d, (void)e, (void)f; OPUS_GAP("opus_create"); }
void audiohost_core_opus_destroy(void *d) { (void)d; OPUS_GAP("opus_destroy"); }
void audiohost_core_opus_reset(void *d) { (void)d; OPUS_GAP("opus_reset"); }
int audiohost_core_opus_packet_samples(const uint8_t *p, int32_t n, uint32_t r) { (void)p, (void)n, (void)r; OPUS_GAP("opus_packet_samples"); }
int audiohost_core_opus_decode(void *d, const uint8_t *p, int32_t n, int16_t *o, int fs) { (void)d, (void)p, (void)n, (void)o, (void)fs; OPUS_GAP("opus_decode"); }

static void *g2h(void *ctx, uint64_t a, uint64_t n, int w) {   // the sandbox only (heap and stack of the guest arms)
    (void)ctx, (void)w;
    return a >= FD_BUF && n <= 0x40000 && a + n <= FD_BUF + 0x40000 ? (void *)(uintptr_t)a : 0;
}

static const NxSdkRow *find_row(const char *name) {
    const NxSdkRow *(*const parts[])(uint32_t *) = {syshost__sdk_util_rows, syshost__sdk_os_rows, syshost__sdk_image_rows, audiohost_sdk_table};
    for (size_t p = 0; p < sizeof parts / sizeof parts[0]; p++) {
        uint32_t n;
        const NxSdkRow *r = parts[p](&n);
        for (uint32_t i = 0; i < n; i++) if (!strcmp(r[i].mangled, name)) return &r[i];
    }
    return 0;
}

// Integer-only signatures: every argument is passed in a 64-bit register (AAPCS64 and SysV x86-64 leave the upper
// bits of a narrower argument unspecified, and the callee reads only the low part), the result read from x0 / rax.
typedef uint64_t (*Fn6)(const NxSdkEnv *, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "--variant")) {   // the spec's functions whose row has no layout variant for that build
        if (fd_load(argv[3]) < 0) return 2;
        size_t bl = strlen(argv[2]);
        for (int i = 0; i < fd_nfn; i++) {
            const NxSdkRow *row = find_row(fd_fns[i].name);
            if (row && row->variants && (bl < 16 || !strstr(row->variants, argv[2]))) printf("%s\n", fd_fns[i].name);
        }
        return 0;
    }
    if (argc != 4) { fprintf(stderr, "usage: fd_row <resolved spec> <cases> <seed> | --variant <sdk build id> <resolved spec>\n"); return 2; }
    if (mmap((void *)FD_BUF, 0x40000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) != (void *)FD_BUF) {
        perror("fd_row: mmap");
        return 2;
    }
    if (fd_load(argv[1]) <= 0) return 2;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_NODEFER;
    for (int s = 0, sigs[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGVTALRM}; s < 5; s++) sigaction(sigs[s], &sa, 0);
    uint64_t cases = strtoull(argv[2], 0, 0), seed = strtoull(argv[3], 0, 0);
    const char *plant = getenv("FD_PLANT");
    NxSdkEnv env = {sizeof env, 0, g2h, 0, 0};
    for (int i = 0; i < fd_nfn; i++) {
        FdFn *x = &fd_fns[i];
        const NxSdkRow *row = find_row(x->name);
        if (!row) { printf("S %s %llx no-row\n", x->name, (unsigned long long)x->addr); continue; }
        if (strpbrk(row->sig, "fdv")) { printf("S %s %llx row-sig-not-integer\n", x->name, (unsigned long long)x->addr); continue; }
        for (uint64_t cs = 0; cs < cases; cs++) {
            static FdRegs r;
            if (fd_gen(x, seed, cs, &r)) return 2;
            if (plant && !strcmp(plant, x->name)) {   // a length or output argument one low, else the object 4 bytes off
                if (r.nx > 1 && (strstr(x->args, "cap:") || strstr(x->args, "len:") || !strncmp(x->args, "jdec", 4))) r.x[1] -= 1;
                else if (r.nx > 0) r.x[0] += 4;
            }
            static volatile uint64_t x0;
            x0 = 0;
            struct itimerval it = {{0, 0}, {0, 300000}}, off = {{0, 0}, {0, 0}};   // 300 ms of CPU, as harness.c
            int k = sigsetjmp(fd_jb, 1);
            if (k == 0) {
                fd_jb_on = 1;
                setitimer(ITIMER_VIRTUAL, &it, 0);
                x0 = ((Fn6)row->fn)(&env, r.x[0], r.x[1], r.x[2], r.x[3], r.x[4], r.x[5]);
            }
            setitimer(ITIMER_VIRTUAL, &off, 0);
            fd_jb_on = 0;
            char ret[40], heap[96];
            fd_ret(x, x0, 0, ret, sizeof ret);
            if (k) snprintf(ret, sizeof ret, "-");
            fd_heap(heap, sizeof heap);
            printf("F %s %llu %s ret=%s %s stk=- img=- abi=- trace=- enter=-\n", x->name, (unsigned long long)cs, OUT[k], ret, heap);
        }
    }
    return 0;
}
